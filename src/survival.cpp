#include "title_revision.h"
#include "survival.h"
#include "survival_music.h"
#include "sound_event.h"
#include "debug_menu.h"
#include "cheat_codes.h"
#include "survival_pages.h"
#include <atomic>
#include <mutex>
#include "survival_arena.h"
#include "achievements.h"
#include "host/profile.h"
#include "platform/host_time.h"
#include <cwchar>
#include <algorithm>
#include <iterator>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

extern "C" ptrdiff_t xbox_GetMemoryOffset(void);
namespace {
template<typename T> T &ram(unsigned address) {
    return *reinterpret_cast<T *>(xbox_GetMemoryOffset()+address);
}
using Word=uint16_t;
using survival::Point;
struct Stage {
    const char *name, *file;
    unsigned start;
    float faceX,faceZ;
};
constexpr Stage stages[] = {
    {"Dearborn Outskirts", "ARCBIN\\ARCMAP1", 0x1f1834eb},
    {"University", "ARCBIN\\ARCMAP2", 0x1f1854eb},
    {"Nathaniel Payne Museum", "ARCBIN\\ARCMAP3", 0x1f1824eb},
    {"Colonial Dearborn", "ARCBIN\\ARCMAP4", 0x1f1834eb},
    {"Civil War Dearborn", "ARCBIN\\ARCMAP5", 0x1f1834eb, -1,0},
    {"Evil Dearborn", "ARCBIN\\ARCMAP6", 0x1f1854eb},
    {"Payne's Temple", "BINXMF\\BOSS1", 0x0a3027da},
    {"Civil War Showdown", "BINXMF\\BOSS2", 0x1f7e7398},
    {"Queen's Lair", "BINXMF\\BOSS3", 0x0a3027da},
    {"Lumber Yard", "BINXMF\\EDMAP1", 0x0215bed2, -1,0},
    {"Police Station", "BINXMF\\EDMAP2", 0x0d167e3a, -.6f,.8f}
};
using Record=survival::Counters;
struct Locator { float x,z; unsigned tag; float y,dx,dy,dz; unsigned type; };
static_assert(sizeof(Locator)==32);
enum class Phase { off, queued, loading, playing, finished };
struct Run {
    Phase phase=Phase::off;
    unsigned stage=0,wave=1,size=0,completed=0,kills=0,goal=0;
    unsigned markers=0,rotation=0;
    Word marker[survival::maxMarkers]{};
    double ticks=0; // simulation ticks at 30 Hz, including fractional frames
    double nextFootstep=0, nextBolt=0, nextBlood=0;
    survival::Book book;
    bool assisted=false, cheated=false;
} run;

// Standalone Arcade shares only the pickups and their gameplay clock.
// No page, wave, achievement or personal-best state is needed there.
struct Drops {
    bool arcade=false,owned[100]{};
    unsigned arcadeKills=0,nextDrop=4,last=0;
    SurvivalDrop queued{};
    double ticks=0,born[100]{},speedUntil=0,ammoUntil=0;
    double updateStep=0;
    int32_t strengthFrames=0;
    unsigned strengthAlpha=0;
} drops;

// The interpreter owns the deck and guest memory. Input and presentation
// share a read-only copy of the three offers and a single pending action.
std::mutex bookLock;
std::atomic<bool> reading{false};
survival::Spread spread;
uint64_t edition=0;
bool choose=false,reroll=false;
bool inPlay() { return run.phase==Phase::playing; }

void dealPages(bool redraw) {
    survival::Spread next;
    next.wave=run.wave;
    next.kills=run.kills;
    // One extra pick for the wave crossing each threshold. A wave
    // contains at most 24 enemies, so it can cross only one threshold.
    if (run.completed/50 != (run.completed-run.size)/50)
        next.milestone=run.completed/50*50;
    next.edition=++edition;
    run.book.deal(next,redraw ? &spread : nullptr);
    spread=next;
    choose=reroll=false;
    reading.store(true);
}
void discardPages() {
    std::lock_guard<std::mutex> lock(bookLock);
    reading.store(false);
    spread={};
    choose=reroll=false;
    run.book.restore();
}

struct Result {
    bool pending=false, retired=false, saved=true;
    Record score{};
} result;
host::Path records;
struct Board {
    const wchar_t *section;
    Record scores[std::size(stages)]{};
};
Board clean{L"Personal Bests"}, cheated{L"Cheats Used"};
const char *medals[]{"","Bronze","Silver","Gold"};
Record current() { return {static_cast<unsigned>(run.ticks/30.),run.kills,run.wave}; }
void updateGoals() {
    if (run.assisted || run.cheated || !run.markers) return;
    const unsigned seconds=current().seconds;
    const unsigned progress=survival::tier(run.kills,survival::killGoals)+survival::tier(seconds,survival::timeGoals);
    if (progress>run.goal) {
        achievements_survival(run.kills,seconds);
        run.goal=progress;
    }
}
std::wstring recordKey(unsigned stage) {
    std::string name=stages[stage].file;
    return {name.begin(),name.end()};
}
bool recordBest() {
    // This file holds only personal records. No live run state is serialized.
    const auto score=result.score;
    auto &board=run.cheated ? cheated : clean;
    auto &b=board.scores[run.stage];
    const Record next={std::max(score.seconds,b.seconds),std::max(score.kills,b.kills),std::max(score.wave,b.wave)};
    wchar_t line[72];
    std::swprintf(line,std::size(line),L"%u %u %u",next.seconds,next.kills,next.wave);
    if (records.empty() || !host::write_setting(records,board.section,recordKey(run.stage),line)) return false;
    b=next;
    return true;
}
Locator &loc(unsigned i) {
    return ram<Locator>(ram<unsigned>(ram<unsigned>(TITLE_DATA(0x16d5e4))+0x44)+32*i);
}
void findMarkers() {
    const Stage &stage=stages[run.stage];
    const unsigned count=ram<unsigned>(ram<unsigned>(TITLE_DATA(0x16d5e4))+0x18);
    run.markers=0;
    const auto &arena=survival::arena(run.stage);
    Point start{};
    for (unsigned i=0;i<count;++i) if (loc(i).tag==stage.start) {
        auto &m=loc(i);
        if (arena.start.y) { m.x=arena.start.x; m.y=arena.start.y; m.z=arena.start.z; }
        start={m.x,m.y,m.z};
        if (stage.faceX || stage.faceZ) { m.dx=stage.faceX; m.dy=0; m.dz=stage.faceZ; }
        break;
    }
    // Each enemy needs its own native locator. Use only spawn entries,
    // preserving the start, props, cameras and mission trigger records.
    for (unsigned i=0;i<count && run.markers<arena.spawnCount;++i) {
        auto &m=loc(i);
        if (Word(m.type)<0xfffe || !m.tag || m.tag==stage.start ||
            (i && loc(i-1).tag==m.tag)) continue;
        const Point p=arena.spawns[run.markers];
        const float dx=start.x-p.x,dz=start.z-p.z;
        const float inv=1.f/std::sqrt(std::max(dx*dx+dz*dz,0.0001f));
        m={p.x,p.z,m.tag,p.y,dx*inv,0,dz*inv,0xfffe};
        run.marker[run.markers++]=Word(i);
    }
}

// Pick the next group without stacking actors or spawning them on Ash.
// The first mission starts before the player object has been constructed.
unsigned waveMarkers(unsigned player, Word (&ids)[survival::maxEnemies]) {
    const auto &arena=survival::arena(run.stage);
    const unsigned opener=arena.waveLimit>=24 ? 6u : 4u;
    const unsigned normal=opener+2*std::min(run.wave-1,arena.waveLimit);
    // Extra bodies still need distinct reachable locators and a free actor slot.
    const unsigned target=std::min(arena.waveLimit,normal*((recomp_debug_cheats()&CHEAT_HORDE)?2u:1u));
    struct Candidate { Word id; float approach; };
    Candidate candidates[survival::maxMarkers];
    const Point ash=player ? Point{ram<float>(player+0x98),0,ram<float>(player+0xa0)} : arena.start;
    unsigned n=0;
    for (unsigned i=0;i<run.markers;++i) {
        const Word id=run.marker[(i+3*(run.wave-1))%run.markers];
        const auto &p=loc(id);
        const float dx=p.x-ash.x,dz=p.z-ash.z;
        if ((player || run.stage==1) && dx*dx+dz*dz<24.f*24.f) continue;
        const float walk=run.stage==1 ? survival::approachLength(run.stage,{p.x,0,p.z},ash) : 0.f;
        candidates[n++]={id,std::max(210.f,walk)};
        if (n==target && run.stage!=1) break;
    }
    if (run.stage==1) {
        // Rotate nearby entries as usual. Fill larger waves from the next
        // closest streets instead of sending a lone Deadite the long way round.
        std::stable_sort(candidates,candidates+n,[](Candidate a,Candidate b) {
            return a.approach<b.approach;
        });
    }
    n=std::min(n,target);
    for (unsigned i=0;i<n;++i) ids[i]=candidates[i].id;
    return n;
}

// Compile a compact four-state native Arcade mission into the ARC1_1
// buffers. Only the first pass goes through the loader's tag resolver.
// Subsequent waves already have indices and recycle the same actor slots.
struct Script {
    Word *states=&ram<Word>(ram<unsigned>(TITLE_DATA(0x161ae04)));
    Word *words=&ram<Word>(ram<unsigned>(TITLE_DATA(0x161ae08)));
    Word pos=0;
    void mark() { *states++=pos; }
    void emit(std::initializer_list<Word> op) { for (Word v:op) words[pos++]=v; }
    void wait(Word flag) {
        mark(); emit({0x8005});
        for (Word i=1;i<=run.size;++i) emit({flag,i,0});
        emit({0xffff}); mark();
    }
};
// Property rows in the retail CharProp table. Each model carries its own
// native rig, attack set and enemy class. Keep two ordinary Deadites even
// on the smallest stage, and vary the mix independently of the map's era.
Word waveModel(unsigned slot) {
    constexpr Word modern[]={41,46,28,36,43,27,45,29,37,30,42,26,31,32,44,33};
    constexpr Word colonial[]={49,48,51,52,34,35,47};
    constexpr Word historic[]={38,53,39}; // Union, skeleton, Confederate
    const unsigned w=run.wave, n=run.rotation+w-1;
    const unsigned back=run.size-slot;
    const Word dog=Word(8+n%2);
    const Word brute=w>=10 && w%3!=1 ? 55 : 56;
    const Word elite=w>=9 && w%3!=0 ? 12 : 67;
    const Word guardian=w>=12 && w%3!=2 ? 11 : 10;
    if (back==0 && w>=2) return dog;
    if (back==1 && w>=4) {
        if (w>=8 && w%3==2) return guardian;
        if (w>=6 && w%3==0) return elite;
        return brute;
    }
    if (slot>2 && back==2 && w>=6) {
        if (w>=8 && w%3==0) return guardian;
        return w%3==1 ? elite : brute;
    }
    if (slot>2 && back==3 && w>=10)
        return w%4==0 ? Word(17-dog) : w%3==1 ? guardian : w%3==2 ? elite : brute;
    // Rotate each era independently. Deal its models without replacement,
    // even on late waves with more than twenty different attackers.
    constexpr char order[]="MCHMCMHMCM" "MCHMMCMMCM" "MCMMMM";
    static_assert(sizeof(order)-1>=survival::maxEnemies-4);
    const char *current=order+slot-1;
    const unsigned offset=unsigned(std::count(order,current,*current));
    if (*current=='C') return colonial[(n+offset)%std::size(colonial)];
    if (*current=='H') return historic[(n+offset)%std::size(historic)];
    return modern[(n+offset)%std::size(modern)];
}

struct Enemy {
    Word kind;
    unsigned modelKey;
    Word health;
};
Enemy enemy(unsigned slot,Word hp) {
    const Word model=waveModel(slot);
    const unsigned table=ram<unsigned>(TITLE_DATA(0x161d984));
    if (!table || model>=ram<unsigned>(TITLE_DATA(0x161db20))) return {3,0,hp};
    const unsigned row=table+120u*model;
    const unsigned key=ram<unsigned>(row+0x1c);
    const Word kind=ram<uint8_t>(row+0x21);
    if (!key) return {3,0,hp};
    // Hounds should be quick to put down. The big rigs take more hits.
    switch (kind) {
        case 3: return {kind,key,hp};
        case 4: return {kind,key,Word(hp*5/4)};
        case 5: return {kind,key,Word(hp*3/2)};
        case 6: return {kind,key,Word(hp*7/4)};
        case 8: return {kind,key,Word(hp*3/5)};
        default: return {3,0,hp};
    }
}

// The slow Guardian gets first pick. On University the charging brutes
// and hounds can overrun the turn into the college and follow the wrong
// side of the wall. Give them a clear run-up, then let the regular
// Deadites take the longer, winding routes.
void positionSpecials(Word *ids,const Enemy *group,unsigned player) {
    const Point ash{ram<float>(player+0x98),0,ram<float>(player+0xa0)};
    bool assigned[survival::maxEnemies]{};
    auto place=[&](unsigned slot,float desired) {
        unsigned best=slot;
        float error=1.e9f;
        for (unsigned i=0;i<run.size;++i) {
            if (assigned[i]) continue;
            const auto &p=loc(ids[i]);
            const float direct=std::hypot(p.x-ash.x,p.z-ash.z);
            if (direct<48.f) continue;
            const float walk=survival::approachLength(run.stage,{p.x,0,p.z},ash);
            const float detour=group[slot].kind==6 ? 0.f : std::max(0.f,walk-direct);
            const float score=std::abs(walk-desired)+2.f*detour;
            if (score>=error) continue;
            error=score;
            best=i;
        }
        std::swap(ids[slot],ids[best]);
        assigned[slot]=true;
    };
    for (unsigned i=0;i<run.size;++i)
        if (group[i].kind==6) place(i,65.f);
    if (run.stage==1) for (unsigned i=0;i<run.size;++i) {
        if (group[i].kind==5) place(i,100.f);
        if (group[i].kind==8) place(i,135.f);
    }
}

Word buildWave(bool initial) {
    Script s;
    Word ids[survival::maxEnemies]{};
    const unsigned player=initial ? 0 : ram<unsigned>(TITLE_DATA(0x1619bdc));
    run.size=waveMarkers(player,ids);
    // Ramp up the crowd first, then taper the extra health per wave.
    const unsigned level=run.wave-1;
    const unsigned late=level>16 ? level-16 : 0;
    const Word hp=Word(215+15*std::min(level,16u)+5*std::min(late,100u));
    s.mark();
    s.emit({0x8016,0,0x800a,0x8036,800,0x8024,800,0x801a,4,0,0x801a,15,36,0x800c});
    s.mark(); s.emit({0x8005,4,4,0xffff}); s.mark();
    s.mark();
    // The loader reserves 3,000 extra words beyond ARC1_1's 425
    // (0x161ade8). Each actor costs 28 words including both waits.
    static_assert(35+28*survival::maxEnemies<=survival::routeOffsetWords);
    Enemy group[survival::maxEnemies]{};
    for (Word i=0;i<run.size;++i) group[i]=enemy(i+1,hp);
    if (player) positionSpecials(ids,group,player);
    for (Word i=1;i<=run.size;++i) {
        const Word id=ids[i-1];
        const unsigned marker=initial ? loc(id).tag : id;
        s.emit({0x8000,i,9,group[i-1].kind,Word(marker),Word(marker>>16),0,0});
    }
    for (Word i=1;i<=run.size;++i) {
        // Force the property key before assigning health. The default
        // picker has no random entries for most non-human classes.
        const auto key=group[i-1].modelKey;
        if (key) s.emit({0x8009,2,Word(key),Word(key>>16),i,0});
        s.emit({0x8009,0,group[i-1].health,0,i,0});
    }
    s.wait(2); // created
    s.mark();
    s.emit({0x8001,1,Word(run.size),1,0xffff,0});
    // Supplies and spells share the scored-kill drop pool.
    s.wait(0); // defeated
    s.mark();
    for (Word i=1;i<=run.size;++i) s.emit({0x800d,i});
    s.mark(); s.emit({0x8005,0xffff}); s.mark();
    ram<Word>(TITLE_DATA(0x165a09c))=0;
    ram<Word>(TITLE_DATA(0x165a178))=Word(run.size);
    return s.pos;
}
void sampleKills() {
    // A native respawn can decrement the unsigned Arcade count. Never
    // mistake a wrapped counter for a completed wave.
    const Word kills=ram<Word>(TITLE_DATA(0x165a09c));
    if (kills<=run.size) run.kills=run.completed+kills;
}
}

bool survival::readBook(Spread &view) {
    if (!reading.load()) return false;
    std::lock_guard<std::mutex> lock(bookLock);
    if (!reading.load()) return false;
    view=spread;
    return true;
}
bool survival::turnPage(Action action) {
    std::lock_guard<std::mutex> lock(bookLock);
    if (!reading.load() || choose || reroll) return false;
    switch (action) {
    case Action::previous: spread.move(2); break;
    case Action::next: spread.move(1); break;
    case Action::take: choose=true; break;
    case Action::reroll:
        if (!spread.rerolls) return false;
        reroll=true;
        break;
    }
    return true;
}
extern "C" int survival_reading() { return reading.load(); }
extern "C" int survival_hold() {
    if (!reading.load()) return 0;
    std::lock_guard<std::mutex> lock(bookLock);
    if (!reading.load()) return 0;
    if (reroll) {
        ++run.book.spent;
        dealPages(true);
    }
    if (choose) {
        run.book.apply(spread.choices[spread.selected]);
        choose=false;
        if (spread.twoLeft()) {
            spread.claimed=spread.selected;
            spread.move(1);
            run.book.vitals(spread);
            spread.edition=++edition;
            return 1;
        }
        reading.store(false);
        return 0;
    }
    return 1;
}
// The pickup manager allocates one of 100 slots and reuses a slot
// after collection or its normal fade. Time only these drops by the run
// clock, so quick references, level-ups and frame rate cannot age them.
namespace {
constexpr unsigned pickupBase=TITLE_DATA(0x1620e24), pickupStride=0x104;
unsigned scrollOpacity(double remainingTicks) {
    return unsigned(std::min(1.,std::max(0.,remainingTicks/30.))*256.+.5);
}
void advanceScrolls(float step) {
    drops.ticks+=step;
    // Extra Strength uses the native damage timer, which counts updates
    // (and goes negative), not 30 Hz ticks. Smooth the conversion to a
    // second and only brighten a fading fist when the spell refreshes.
    drops.updateStep+=drops.updateStep ? (step-drops.updateStep)/16. : step;
    const int32_t left=ram<int32_t>(TITLE_DATA(0x16042a4));
    if (left<=0) drops.strengthAlpha=0;
    else if (left!=drops.strengthFrames) {
        const unsigned alpha=scrollOpacity(left*drops.updateStep);
        drops.strengthAlpha=left>drops.strengthFrames ? alpha : std::min(alpha,drops.strengthAlpha);
    }
    drops.strengthFrames=left;
}
bool canDrop() {
    return (drops.arcade || (inPlay() && run.markers && !reading.load())) &&
           (ram<unsigned>(TITLE_DATA(0x165a08c))&1) && !ram<unsigned>(TITLE_DATA(0x165a040));
}
}
extern "C" void survival_arcade_tick(float step,int enabled) {
    if (run.phase!=Phase::off) return;
    if (!enabled) {
        if (drops.arcade) drops=Drops{};
        return;
    }
    drops.arcade=true;
    if (step>0 && step<=8.f && !ram<unsigned>(TITLE_DATA(0x1628158)) && !ram<unsigned>(TITLE_DATA(0x165a040)))
        advanceScrolls(step);
}
extern "C" void survival_scored_kill(uint32_t enemy) {
    if (!canDrop() || !enemy || enemy==ram<unsigned>(TITLE_DATA(0x1619bdc))) return;
    const unsigned killed=ram<Word>(TITLE_DATA(0x165a09c));
    if (!drops.arcade && (!killed || killed>run.size)) return;
    const unsigned total=drops.arcade ? ++drops.arcadeKills : run.completed+killed;
    if (total<drops.nextDrop || drops.queued.item) return;
    // The scoring routine has already validated and read this actor.
    const float x=ram<float>(enemy+0x98), y=ram<float>(enemy+0x9c), z=ram<float>(enemy+0xa0);
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return;
    unsigned active=0;
    for (unsigned i=0;i<100;++i) {
        const unsigned p=pickupBase+i*pickupStride;
        if (drops.owned[i] && ram<unsigned>(p) && ++active>=(drops.arcade ? 1u : 4u)) return;
    }
    if (drops.arcade) {
        drops.queued={x,y,z,205,1};
        drops.nextDrop=total+10;
        return;
    }
    const auto loot=run.book.rollDrop(drops.last);
    drops.queued={x,y,z,loot.item,loot.quantity};
    drops.last=loot.item;
    drops.nextDrop=total+3+run.book.random(5);
}
extern "C" int survival_take_drop(SurvivalDrop *out) {
    if (!out || !drops.queued.item || !canDrop()) return 0;
    if (ram<Word>(TITLE_DATA(0x1620e20))>=100) return 0;
    *out=drops.queued;
    drops.queued={};
    return 1;
}
// The pickup pool reuses slots. A native pickup, even one with the
// same artwork, must immediately revert to its original cast and lifetime.
extern "C" void survival_drop_allocated(uint32_t slot,int custom) {
    const unsigned i=(slot-pickupBase)/pickupStride;
    if (i>=std::size(drops.owned)) return;
    drops.owned[i]=custom!=0;
    drops.born[i]=drops.ticks;
}
extern "C" int survival_is_drop(uint32_t slot) {
    const unsigned i=(slot-pickupBase)/pickupStride;
    return i<std::size(drops.owned) && drops.owned[i];
}
extern "C" uint16_t survival_drop_age(uint32_t slot) {
    const unsigned index=(slot-pickupBase)/pickupStride;
    if (index>=std::size(drops.born)) return SURVIVAL_DROP_TICKS;
    const double age=std::max(0.,drops.ticks-drops.born[index]);
    return Word(std::min(double(SURVIVAL_DROP_TICKS),age+1));
}

// Borrow two scroll sprites. Only our tagged pickups reach this handler.
// These are always run-clock deadlines, never permanent inventory grants.
extern "C" int survival_cast_boost(unsigned spell) {
    if (!inPlay() && !drops.arcade) return 0;
    if (spell==5) drops.speedUntil=drops.ticks+6*30;
    else if (spell==6 && inPlay()) drops.ammoUntil=drops.ticks+10*30;
    else return 0;
    return 1;
}
extern "C" int survival_free_ammo() {
    return inPlay() && drops.ticks<drops.ammoUntil;
}
extern "C" float survival_move_scale() {
    const float base=(recomp_debug_cheats()&CHEAT_SPEED)?1.4f:1.f;
    return (inPlay() || drops.arcade) && drops.ticks<drops.speedUntil ? base*1.25f : base;
}

extern "C" int survival_strike(unsigned target,unsigned source,unsigned attack,int damage) {
    if (!inPlay()) return damage;
    return run.book.strike(attack,damage,target,source);
}
extern "C" int survival_block_health() {
    return inPlay() && run.book.rank(survival::Power::bloodMoney);
}
static bool triggerHappy() {
    if (!inPlay() || !run.book.rank(survival::Power::trigger)) return false;
    unsigned gun=ram<unsigned>(TITLE_DATA(0x16040a4));
    return gun==15 || gun==17;
}
extern "C" float survival_fire_step(uint32_t actor,float step) {
    if ((!inPlay() && !drops.arcade && !(recomp_debug_cheats()&CHEAT_SPEED)) ||
        !actor || ram<unsigned>(TITLE_DATA(0x1619bdc))!=actor) return step;
    const unsigned action=ram<unsigned>(actor+8);
    // Match the footfall cadence to the stride without speeding up attacks.
    if (action>=1 && action<=5) return step*survival_move_scale();
    if (!triggerHappy()) return step;
    if (action==94) return step*2; // reload
    if (action<6 || action>9) return step;
    // The shot is a discrete animation event. A slow frame must still
    // visit frame four before accelerating the rest of the cycle.
    const unsigned frame=ram<Word>(actor+0x18);
    return frame<4 ? std::min(step*2,4.f-frame) : step*2;
}
extern "C" void survival_extra_shell(unsigned pool) {
    if (survival_free_ammo() || !triggerHappy() || pool<1 || pool>3) return;
    auto &spare=ram<int16_t>(TITLE_DATA(0x163604)+16*pool);
    auto &clip=ram<int16_t>(TITLE_DATA(0x163606)+16*pool);
    if (spare>0) --spare;
    else if (clip>0) --clip;
}

extern "C" void survival_init(const wchar_t *directory) {
    if (!directory || !*directory) return;
    records=host::profile_path(directory) / "Deadite-Survival.ini";
    for (auto *board:{&clean,&cheated}) for (unsigned i=0;i<std::size(stages);++i) {
        const auto line = host::setting(records,board->section,recordKey(i));
        Record b;
        board->scores[i]=std::swscanf(line.c_str(),L"%u %u %u",&b.seconds,&b.kills,&b.wave)==3 ? b : Record{};
    }
}
const survival::Arena *survival::activeArena() {
    if (run.phase!=Phase::playing || !run.markers) return nullptr;
    const auto &a=arena(run.stage);
    return a.count ? &a : nullptr;
}
survival::Counters survival::counters() {
    if (!inPlay() && !drops.arcade) return {};
    auto status=inPlay() ? current() : Counters{};
    status.speedAlpha=scrollOpacity(drops.speedUntil-drops.ticks);
    status.ammoAlpha=scrollOpacity(drops.ammoUntil-drops.ticks);
    status.strengthAlpha=drops.strengthAlpha;
    return status;
}
float survival::elapsed() { return static_cast<float>(run.ticks/30.); }
extern "C" unsigned survival_count() { return unsigned(std::size(stages)); }
extern "C" unsigned survival_selected() { return run.stage; }
extern "C" const char *survival_name(unsigned index) { return index<survival_count() ? stages[index].name : ""; }
extern "C" void survival_preview(unsigned index,char *out,size_t length) {
    if (index>=survival_count()) { *out=0; return; }
    const Record &r=clean.scores[index];
    if (!r.wave)
        snprintf(out,length,"Bronze %u min    Silver %u min    Gold %u min",
                 survival::timeGoals[0]/60,survival::timeGoals[1]/60,survival::timeGoals[2]/60);
    else snprintf(out,length,"Clean%s%s   %u kills   %u:%02u   Wave %u",
                  r.seconds>=survival::timeGoals[0] ? "   " : "",medals[survival::tier(r.seconds,survival::timeGoals)],
                  r.kills,r.seconds/60,r.seconds%60,r.wave);
}
extern "C" void survival_cheat_preview(unsigned index,char *out,size_t length) {
    *out=0;
    if (index>=survival_count()) return;
    const auto &r=cheated.scores[index];
    if (!r.wave) return;
    snprintf(out,length,"Cheated   %s   %u kills   %u:%02u   Wave %u",
             medals[survival::tier(r.seconds,survival::timeGoals)],r.kills,r.seconds/60,r.seconds%60,r.wave);
}
extern "C" void survival_mark_cheats() {
    // A toggle in Extras can be followed immediately by End Survival,
    // with no playable frame between the two menus.
    if (run.phase!=Phase::off && run.phase!=Phase::finished) run.cheated=true;
}
extern "C" int survival_active() { return run.phase!=Phase::off; }
// A single Lightning cast can request hundreds of copies of its impact
// sound in a crowd. Coalesce only those bursts and repeated enemy steps
// before they take up the game's limited positional voices. Weapon, speech,
// and looping sounds always follow the normal playback path.
extern "C" int survival_skip_sound(uint32_t event) {
    if (!inPlay()) return 0;
    using game_audio::eventHash;
    auto burst=[](double &next,double ticks) {
        if (run.ticks<next) return 1;
        next=run.ticks+ticks;
        return 0;
    };
    switch (event) {
    case eventHash("AI_RUN_CONC"):   case eventHash("AI_WALK_CONC"):
    case eventHash("AI_RUN_STONE"):  case eventHash("AI_WALK_STONE"):
    case eventHash("AI_RUN_WOOD"):   case eventHash("AI_WALK_WOOD"):
    case eventHash("AI_RUN_DIRT"):   case eventHash("AI_WALK_DIRT"):
    case eventHash("AI_RUN_GRASS"):  case eventHash("AI_WALK_GRASS"):
    case eventHash("AI_RUN_CARPET"): case eventHash("AI_WALK_CARPET"):
    case eventHash("AI_RUN_MARBLE"): case eventHash("AI_WALK_MARBLE"):
    case eventHash("AI_RUN_MUD"):    case eventHash("AI_WALK_MUD"):
    case eventHash("BLOODY_FEET"):
        return burst(run.nextFootstep,1.5);
    case eventHash("SPELL_LIGHT_M_HIT"): return burst(run.nextBolt,3);
    case eventHash("BLOOD_SQUIRTS"):     return burst(run.nextBlood,2);
    default: return 0;
    }
}
extern "C" int survival_begin(unsigned index) {
    if (index>=survival_count()) return 0;
    discardPages();
    run=Run{};
    drops=Drops{};
    run.book.rng=(unsigned(xbox_HostNowNs()/1000000) ^ unsigned(edition*2654435761u) ^ (index<<20)) | 1u;
    drops.nextDrop=2+run.book.random(3); // A pickup by the fourth kill, even on small maps.
    result=Result{};
    run.stage=index;
    run.rotation=unsigned(xbox_HostNowNs()/1000000)%1009;
    run.phase=Phase::queued;
    if (cheat_gameplay(recomp_debug_cheats())) survival_mark_cheats();
    return 1;
}
extern "C" void survival_map() {
    if (run.phase!=Phase::queued) return;
    run.phase=Phase::loading;
    survival_music_start(run.book.rng);
    const auto file=stages[run.stage].file;
    snprintf(&ram<char>(TITLE_DATA(0x163e520)),128,"MAPS\\%s.XMF",file);
    snprintf(&ram<char>(TITLE_DATA(0x163e5a0)),128,"MAPS\\%s.BIN",file);
    strcpy(&ram<char>(TITLE_DATA(0x163e620)),"MAPS\\NAI\\ARCMAP1\\ARC1_1.NAI");
}
extern "C" Word survival_mission() {
    if (survival::prepareArena(run.stage,ram<unsigned>(TITLE_DATA(0x16d5e4)))) findMarkers();
    else fprintf(stderr,"[SURVIVAL] Invalid arena geometry on stage %u\n",run.stage);
    ram<unsigned>(TITLE_DATA(0x161ae18))=stages[run.stage].start;
    ram<Word>(ram<unsigned>(TITLE_DATA(0x161ae00))+0x28)=4;
    run.phase=Phase::playing;
    return buildWave(true);
}
extern "C" void survival_advance(uint32_t context) {
    if (run.phase!=Phase::playing || !run.markers || ram<Word>(context)!=0) return;
    Word &state=ram<Word>(context+2);
    if (reading.load()) return;
    if (state==2) {
        run.completed+=run.size;
        run.kills=run.completed;
        ram<Word>(TITLE_DATA(0x165a09c))=0;
        run.book.harvest(run.kills);
        updateGoals();
        std::lock_guard<std::mutex> lock(bookLock);
        dealPages(false);
    } else if (state==3) {
        ++run.wave;
        // The native allocator searches from the last slot it used. Start
        // back at the front so freed actors and their render data get
        // reused instead of touching all 140 slots. Slot zero is Ash.
        ram<Word>(TITLE_DATA(0x16dc50))=1;
        ram<Word>(TITLE_DATA(0x161ae14))=buildWave(false);
        state=0; // native increment resumes at spawn, skipping the starter kit
    }
}
extern "C" int survival_damage(int damage) {
    if (damage<=0 || run.phase!=Phase::playing) return damage;
    const int bonus=5*int(std::min(40u,run.wave-1));
    return run.book.defend(std::min(32767,damage+(damage*bonus+99)/100));
}
extern "C" void survival_tick(float step,int assisted) {
    if (!inPlay() || reading.load() || ram<unsigned>(TITLE_DATA(0x165a040)) || ram<unsigned>(TITLE_DATA(0x16d5d0))!=1 ||
        ram<unsigned>(TITLE_DATA(0x1628158)) || ram<unsigned>(TITLE_DATA(0x1609e20)) || ram<unsigned>(TITLE_DATA(0x163d21c)) ||
        ram<unsigned>(TITLE_DATA(0x163d210)) || ram<unsigned>(TITLE_DATA(0x163d388))) return;
    if (!run.markers) {
        // Missing locators must not turn an empty map into a timed medal.
        ram<unsigned>(TITLE_DATA(0x165a040))=1;
        return;
    }
    if (cheat_gameplay(recomp_debug_cheats())) survival_mark_cheats();
    if (assisted) run.assisted=true;
    if (step>0 && step<=8.f) {
        advanceScrolls(step);
        run.ticks=drops.ticks;
        run.book.grace=std::max(0.f,run.book.grace-step);
    }
    sampleKills();
    run.book.harvest(run.kills);
    updateGoals();
}
extern "C" void survival_finish(int retired) {
    if (run.phase!=Phase::playing) return;
    sampleKills(); updateGoals();
    result={true,retired!=0,true,current()};
    discardPages();
    run.phase=Phase::finished;
    survival_music_stop();
    drops=Drops{};
    if (!run.assisted && run.markers) result.saved=recordBest();
}
extern "C" void survival_leave() {
    survival_music_stop();
    drops=Drops{};
    if (run.phase!=Phase::queued) {
        discardPages();
        run.phase=Phase::off;
    }
}
extern "C" int survival_take_results() {
    if (!result.pending) return 0;
    result.pending=false;
    run.phase=Phase::off;
    return 1;
}
extern "C" void survival_hud(char *out,size_t length) {
    auto s=current();
    const unsigned tier=survival::tier(s.seconds,survival::timeGoals);
    if (tier<3)
        snprintf(out,length,"Wave %u   Kills %u   %u:%02u   %s %u:00",
                 s.wave,s.kills,s.seconds/60,s.seconds%60,medals[tier+1],survival::timeGoals[tier]/60);
    else snprintf(out,length,"Wave %u   Kills %u   %u:%02u   Gold",s.wave,s.kills,s.seconds/60,s.seconds%60);
}
extern "C" void survival_caption(unsigned line,char *out,size_t length) {
    bool live=run.phase==Phase::playing;
    auto score=live ? current() : result.score;
    const unsigned tier=survival::tier(score.seconds,survival::timeGoals);
    const auto &b=(run.cheated ? cheated : clean).scores[run.stage];
    *out=0;
    switch (line) {
    case 0:
        snprintf(out,length,"%s    %s",stages[run.stage].name,
                 run.cheated ? "Cheated" : run.assisted ? "Assisted" : "Clean"); break;
    case 1: snprintf(out,length,"%u kills    Wave %u    %u:%02u",score.kills,score.wave,score.seconds/60,score.seconds%60); break;
    case 2:
        if (!tier) snprintf(out,length,"Bronze at %u:00",survival::timeGoals[0]/60);
        else if (tier<3) snprintf(out,length,"%s    Next: %s at %u:00",medals[tier],medals[tier+1],survival::timeGoals[tier]/60);
        else snprintf(out,length,"Gold medal");
        break;
    case 3: if (!b.wave) { snprintf(out,length,"%s",run.cheated ? "First run with cheats" : "First clean run here"); break; }
        snprintf(out,length,"%s   %u kills   %u:%02u   Wave %u",run.cheated ? "Best with cheats" : "Personal bests",
                 b.kills,b.seconds/60,b.seconds%60,b.wave); break;
    case 4:
        if (!run.markers) snprintf(out,length,"This stage has no enemy spawns.");
        else if (run.assisted) snprintf(out,length,"Assisted run - records disabled");
        else if (!result.saved) snprintf(out,length,"Could not save personal bests");
        else if (run.cheated) snprintf(out,length,"%s",live ? "Save to cheat records and end this run?" : "Medals count. Achievements disabled.");
        else if (live) snprintf(out,length,"Save bests and end this run?");
        else snprintf(out,length,"%s",result.retired ? "You walked out alive." : "Dead by dawn.");
        break;
    }
}
