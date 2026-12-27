#include "host/strings.h"
#include "achievements.h"
#include "story_progress.h"
#include "boss_rush.h"
#include "survival.h"
#include "rc_runtime.h"
#include "host/profile.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>

namespace {
using achievements::count;
using achievements::Entry;
constexpr const char *mapFiles[] = {"EDMAP1.BIN","EDMAP2.BIN","EDMAP3.BIN","BOSS1.BIN",
    "EDMAP4.BIN","EDMAP5.BIN","BOSS2.BIN","EDMAP6.BIN","BOSS3.BIN"};
constexpr const wchar_t *locations[] = {L"Dearborn Outskirts",L"Downtown Dearborn",L"Nathaniel Payne Museum",
    L"Payne's Temple",L"Colonial Dearborn",L"Civil War Dearborn",L"Civil War Showdown",L"Evil Dearborn",L"Queen's Lair"};
constexpr unsigned arcadeLocation[] = {0,1,2,4,5,7};
constexpr const wchar_t *arcadeNames[6][5] = {
    {L"Working Out", L"Careful Shooting", L"Fiery End", L"Here, Catch!", L"TV Hell"},
    {L"Deadite Trap", L"Stolen Silver", L"Treasure Hunt", L"Alley McSqueal", L"Harvest Time"},
    {L"Help from the Big Guy", L"Hidden Treasure", L"Museum Ambush", L"Resurrection", L"Tough Crowd"},
    {L"Precision Bombing", L"Stunning Performance", L"Deadite Danger", L"Burn Deadite Burn", L"Forest Clearance"},
    {L"Barrel of Laughs", L"Swashbuckler", L"Big Fight", L"Hail of Bullets", L"Grave Situation"},
    {L"Ring of Death", L"Glittering Prizes", L"Ammo Test", L"Barbequed Slavelords", L"Dead By Dawn!"}
};
constexpr unsigned bossLevel[] = {4,7,9};
constexpr const wchar_t *bossNames[] = {L"Nathaniel Payne",L"Eldridge",L"Trisha"};

constexpr unsigned arcadeClearIndex(unsigned area, unsigned stage) {
    return 16 + (area * 5 + stage) * 2;
}
constexpr unsigned fullHealth = 12;
constexpr unsigned stunningPerformanceRankA = arcadeClearIndex(3,1) + 1;
constexpr unsigned deadByDawn = arcadeClearIndex(5,4);
// Append the bonus encounter after the 76 existing, one-based save-file IDs.
constexpr unsigned crystalLake = deadByDawn + 2;
// Keep existing profile IDs stable. All three rush goals require a full run.
constexpr unsigned rushClear=crystalLake+1, rushSpeed=rushClear+1, rushPerfect=rushSpeed+1;
constexpr unsigned survivalBase = rushPerfect + 1;
static_assert(survivalBase + 6 == count);

achievements::CostumeProgress wardrobeFrom(const std::bitset<count> &earned) {
    achievements::CostumeProgress progress;
    progress.available.set(ASH_ORIGINAL);
    progress.available.set(ASH_CRYSTAL_LAKE, earned.test(crystalLake));
    progress.available.set(ASH_ELM_STREET, earned.test(rushClear));
    progress.available.set(ASH_S_MART, earned.test(fullHealth));
    progress.available.set(ASH_THE_KING, earned.test(stunningPerformanceRankA));
    progress.available.set(ASH_MEDIEVAL, earned.test(bossLevel[0] - 1));
    progress.available.set(ASH_DOOM, earned.test(bossLevel[1] - 1));
    progress.available.set(ASH_ASHLEY_K, earned.test(bossLevel[2] - 1));
    for (unsigned area = 0; area < std::size(arcadeNames); ++area) {
        unsigned clears = 0;
        for (unsigned stage = 0; stage < std::size(arcadeNames[area]); ++stage)
            clears += earned.test(arcadeClearIndex(area, stage));
        progress.bestAreaClears = std::max(progress.bestAreaClears, clears);
        if (clears) ++progress.areasCleared;
    }
    progress.available.set(ASH_DEADITE, progress.bestAreaClears == 5);
    progress.available.set(ASH_PRESIDENTIAL, progress.areasCleared == std::size(arcadeNames));
    return progress;
}

struct Goal { Entry entry; std::string rule; };
const auto goals = [] {
    std::array<Goal,count> result;
    auto condition = [](int address, unsigned value) {
        char text[32];
        snprintf(text,sizeof text,"0xH%04x=%u",address,value);
        return std::string(text);
    };
    for (unsigned i=0;i<9;++i) {
        result[i] = {{locations[i],std::wstring(L"Finish the campaign chapter in ")+locations[i]+L"."},condition(0,i+1)};
    }
    for (unsigned i=0;i<3;++i) {
        result[9+i] = {{std::wstring(bossNames[i])+L" Unscathed",std::wstring(L"Defeat ")+bossNames[i]+L" without taking damage."},
            condition(0,bossLevel[i])+"_"+condition(1,1)};
    }
    result[fullHealth]={{L"One Tough S-Mart Clerk",L"Collect enough health vessels to fully expand Ash's health meter."},condition(4,1)};
    result[13]={{L"Power from the Pages",L"Fully expand Ash's magic meter with mana vessels."},condition(5,1)};
    result[14]={{L"Tools of the Trade",L"Collect every campaign weapon in its final upgraded form."},condition(6,1)};
    result[15]={{L"Knowby's Star Pupil",L"Learn every spell in the spellbook."},condition(7,1)};
    for (unsigned map=0;map<6;++map) for (unsigned stage=0;stage<5;++stage) {
        const unsigned slot=map*5+stage, index=arcadeClearIndex(map,stage);
        std::wstring name=arcadeNames[map][stage];
        std::wstring where=std::wstring(L"arcade stage ")+std::to_wstring(stage+1)+L" in "+locations[arcadeLocation[map]];
        auto clear=condition(2,slot+1);
        result[index]={{name,L"Clear "+where+L"."},clear};
        result[index+1]={{name+L" - A Rank",L"Earn an A on "+where+L"."},clear+"_"+condition(3,1)};
    }
    result[crystalLake]={{L"Face Off at Crystal Lake",L"Take a trip to Crystal Lake."},condition(8,1)};
    result[rushClear]={{L"Triple Feature",L"Defeat all three bosses in a single Boss Rush."},condition(9,1)};
    result[rushSpeed]={{L"Express Checkout",L"Finish Boss Rush in under ten minutes."},condition(9,1)+"_"+condition(10,1)};
    result[rushPerfect]={{L"Who's Laughing Now?",L"Finish Boss Rush without taking any damage."},condition(9,1)+"_"+condition(11,1)};
    constexpr const wchar_t *killTitles[]={L"Cleanup on Aisle Five",L"Wholesale Slaughter",L"Out of Stock"};
    constexpr const wchar_t *medals[]={L"Bronze",L"Silver",L"Gold"};
    for (unsigned i=0;i<3;++i) {
        result[survivalBase+i]={{killTitles[i],L"Kill "+std::to_wstring(survival::killGoals[i])+
            L" Deadites in one Survival run."},condition(12+i,1)};
        result[survivalBase+3+i]={{std::wstring(L"Deadite Survival - ")+medals[i],
            L"Survive for "+std::to_wstring(survival::timeGoals[i]/60)+L" minutes in one run."},condition(15+i,1)};
    }
    return result;
}();

struct Tracker {
    rc_runtime_t runtime{};
    std::array<uint8_t,18> signals{};
    std::bitset<count> earned, pendingWrite;
    bool kingUnlocked=false, kingPending=false, kingExhibitSeen=false;
    achievements::CostumeProgress wardrobe = wardrobeFrom({});
    host::Path file;
    std::deque<int> notices;
    uint64_t nextNotice=0, nextRetry=0;
    bool ready=false;
    ~Tracker() { if (ready) rc_runtime_destroy(&runtime); }
} tracker;
std::mutex guard;
int observedMap=0, lastHealth=-1;
bool hurt=false;

// The guest loads nine campaign maps and has a separate set of arcade files.
int campaign(const char *path) {
    if (!path) return 0;
    const size_t len=strnlen(path,128);
    if (len==128) return 0;
    const char *name=path;
    for (size_t i=0;i<len;++i) if (path[i]=='/' || path[i]=='\\') name=path+i+1;
    for (int i=0;i<9;++i) if (host_strcasecmp(mapFiles[i],name)==0) return i+1;
    return 0;
}
void persistCrown() {
    tracker.kingPending=tracker.file.empty() ||
        !host::write_setting(tracker.file,L"Rewards",L"HailToTheKing",L"1") ||
        (tracker.kingExhibitSeen &&
         !host::write_setting(tracker.file,L"Rewards",L"HailToTheKingExhibit",L"1"));
}
void persist(unsigned index) {
    if (!tracker.file.empty() && host::write_setting(tracker.file,L"Unlocked",std::to_wstring(index+1).c_str(),L"1"))
        tracker.pendingWrite.reset(index);
}
uint32_t RC_CCONV readSignal(uint32_t address,uint32_t,void *) {
    return address<tracker.signals.size() ? tracker.signals[address] : 0;
}
void RC_CCONV onEvent(const rc_runtime_event_t *e) {
    if (e->type!=RC_RUNTIME_EVENT_ACHIEVEMENT_TRIGGERED || !e->id || e->id>count) return;
    unsigned index=e->id-1;
    if (tracker.earned.test(index)) return;
    tracker.earned.set(index);
    tracker.pendingWrite.set(index);
    persist(index);
    tracker.notices.push_back(static_cast<int>(index));
}
bool assistedLevel=false;
void evaluate() {
    if (assistedLevel || !tracker.ready) return;
    const auto before = tracker.earned;
    rc_runtime_do_frame(&tracker.runtime,onEvent,readSignal,nullptr,nullptr);
    if (before == tracker.earned) return;
    const auto progress = wardrobeFrom(tracker.earned);
    const auto newlyAvailable = progress.available & ~tracker.wardrobe.available;
    for (int outfit = 1; outfit < ASH_COSTUME_COUNT; ++outfit)
        if (newlyAvailable.test(outfit))
            tracker.notices.push_back(achievements::firstCostumeNotice + outfit);
    tracker.wardrobe = progress;
}
}
extern "C" void achievements_init(const wchar_t *directory) {
    std::lock_guard<std::mutex> lock(guard);
    if (tracker.ready) return;
    if (directory && *directory) tracker.file=host::profile_path(directory) / "EvilDead-Achievements.ini";
    tracker.kingUnlocked=!tracker.file.empty() &&
        host::setting(tracker.file,L"Rewards",L"HailToTheKing")==L"1";
    tracker.kingExhibitSeen=tracker.kingUnlocked &&
        host::setting(tracker.file,L"Rewards",L"HailToTheKingExhibit")==L"1";
    rc_runtime_init(&tracker.runtime);
    tracker.ready=true;
    for (unsigned i=0;i<count;++i) {
        if (!tracker.file.empty() && host::setting(tracker.file,L"Unlocked",std::to_wstring(i+1).c_str())==L"1") {
            tracker.earned.set(i);
            continue;
        }
        int status=rc_runtime_activate_achievement(&tracker.runtime,i+1,goals[i].rule.c_str(),nullptr,0);
        if (status<0) fprintf(stderr,"Achievement %u rule error %d\n",i+1,status);
    }
    tracker.wardrobe = wardrobeFrom(tracker.earned);
    evaluate(); // Arm rules on a neutral frame before the first game event.
}
extern "C" void achievements_mark_assisted() {
    std::lock_guard<std::mutex> lock(guard);
    assistedLevel=true;
    // A later clean level must never evaluate inventory sampled with cheats.
    tracker.signals.fill(0);
}
extern "C" int achievements_assisted() {
    std::lock_guard<std::mutex> lock(guard);
    return assistedLevel;
}
extern "C" void achievements_level_begin() {
    std::lock_guard<std::mutex> lock(guard);
    assistedLevel=false;
    observedMap=0; lastHealth=-1; hurt=false;
}
extern "C" void achievements_player_hurt() {
    std::lock_guard<std::mutex> lock(guard);
    hurt=true;
}
extern "C" void achievements_sample(const char *map,int health,unsigned maxHealth,float maxMana,
                                     const uint32_t *weapons,const uint32_t *spells) {
    const int level=campaign(map);
    if (!level) return;
    std::lock_guard<std::mutex> lock(guard);
    if (assistedLevel) return;
    if (observedMap==level && lastHealth>=0 && health<lastHealth) hurt=true;
    observedMap=level; lastHealth=health;
    // The retail campaign grants the shovel, sword and pistol at slots 2, 9
    // and 13. Their other XBE variants aren't distributed by campaign scripts.
    constexpr unsigned finalWeapons[]={2,7,9,12,13,17,18,19,22,24,25,26};
    bool arsenal=std::all_of(std::begin(finalWeapons),std::end(finalWeapons),[&](unsigned id){return weapons[id]==1;});
    bool book=std::all_of(spells,spells+12,[](uint32_t owned){return owned==1;});
    auto values=tracker.signals;
    // EDMap2 through EDMap5 each place one vessel of each kind. EDMap6's
    // native full-capacity loadout sets these two meters to 1600 and 200.
    values[4]=maxHealth>=1600; values[5]=maxMana>=200.f; values[6]=arsenal; values[7]=book;
    if (values!=tracker.signals) { tracker.signals=values; evaluate(); }
}
extern "C" void achievements_campaign_clear(const char *map) {
    if (story_museum_active()) return;
    const int level=campaign(map);
    if (!level || boss_rush_clear(level)) return;
    const bool crown=level==9 && story_campaign_finished();
    std::lock_guard<std::mutex> lock(guard);
    if (assistedLevel) return;
    if (crown && !tracker.kingUnlocked) {
        tracker.kingUnlocked=true;
        persistCrown();
        tracker.notices.push_back(achievements::firstCostumeNotice+ASH_ROYAL);
    }
    tracker.signals[0]=static_cast<uint8_t>(level);
    tracker.signals[1]=observedMap==level && lastHealth>0 && !hurt;
    evaluate();
    tracker.signals[0]=tracker.signals[1]=0; evaluate();
}
extern "C" void achievements_arcade_clear(unsigned map,unsigned stage,uint32_t score,uint32_t aThreshold) {
    if (map>=6 || stage>=5) return;
    std::lock_guard<std::mutex> lock(guard);
    tracker.signals[2]=static_cast<uint8_t>(map*5+stage+1);
    tracker.signals[3]=score>aThreshold;
    evaluate();
    tracker.signals[2]=tracker.signals[3]=0; evaluate();
}
extern "C" void achievements_crystal_lake_clear() {
    std::lock_guard<std::mutex> lock(guard);
    tracker.signals[8]=1; evaluate();
    tracker.signals[8]=0; evaluate();
}
extern "C" void achievements_survival(unsigned kills,unsigned seconds) {
    std::lock_guard<std::mutex> lock(guard);
    for (unsigned i=0;i<3;++i) {
        tracker.signals[12+i]=kills>=survival::killGoals[i];
        tracker.signals[15+i]=seconds>=survival::timeGoals[i];
    }
    evaluate();
    std::fill(tracker.signals.begin()+12,tracker.signals.end(),0);
    evaluate();
}
extern "C" void achievements_boss_rush_clear(unsigned centiseconds,int unscathed) {
    std::lock_guard<std::mutex> lock(guard);
    tracker.signals[9]=1;
    tracker.signals[10]=centiseconds>0 && centiseconds<10*60*100;
    tracker.signals[11]=unscathed!=0;
    evaluate();
    tracker.signals[9]=tracker.signals[10]=tracker.signals[11]=0;
    evaluate();
}
namespace achievements {
const Entry &entry(unsigned index) {
    // Keep the clue visible while hiding the title. Save IDs and filters stay intact.
    if (index==crystalLake && !story_plus_available()) {
        static const Entry secret{L"???",goals[crystalLake].entry.description,true};
        return secret;
    }
    return goals.at(index).entry;
}
std::bitset<count> unlocked() { std::lock_guard<std::mutex> lock(guard); return tracker.earned; }
bool crownRevealPending() {
    std::lock_guard<std::mutex> lock(guard);
    return tracker.kingUnlocked && !tracker.kingExhibitSeen;
}
void finishCrownReveal() {
    std::lock_guard<std::mutex> lock(guard);
    if (!tracker.kingUnlocked || tracker.kingExhibitSeen) return;
    tracker.kingExhibitSeen=true;
    persistCrown();
}
CostumeProgress costumeProgress() {
    std::lock_guard<std::mutex> lock(guard);
    auto progress=tracker.wardrobe;
    progress.storyCleared=story_plus_available()!=0;
    progress.available.set(ASH_ROYAL,tracker.kingUnlocked);
    return progress;
}
int notification(uint64_t now) {
    std::lock_guard<std::mutex> lock(guard);
    if ((tracker.pendingWrite.any() || tracker.kingPending) && now>=tracker.nextRetry) {
        if (tracker.kingPending) persistCrown();
        for (unsigned i=0;i<count;++i) if (tracker.pendingWrite.test(i)) persist(i);
        tracker.nextRetry=now+5000000000ull;
    }
    if (tracker.notices.empty()) return -1;
    if (tracker.nextNotice && now>=tracker.nextNotice) {
        tracker.notices.pop_front(); tracker.nextNotice=0;
        if (tracker.notices.empty()) return -1;
    }
    if (!tracker.nextNotice) tracker.nextNotice=now+4000000000ull;
    return tracker.notices.front();
}
}
