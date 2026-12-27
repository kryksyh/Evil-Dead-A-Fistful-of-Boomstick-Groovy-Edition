#include "debug_menu.h"
#include "gameplay.h"
#include "controller_input.h"
#include "controller_rumble.h"
#include "cheat_codes.h"
#include "ash_voice.h"
#include "achievements.h"
#include "story_progress.h"
#include "boss_rush.h"
#include "survival.h"
#include "survival_pages.h"
#include "game_map.h"
#include "notebook_ink.h"
#include "player_controls.h"
#include "debug_menu_art.h"
#include "keyboard_art.h"
#include "game_audio_options.h"
#include "host/windows/audio.h"
#include "game_focus.h"
#include "frontend_settings.h"
#include "costume_preview.h"
#include "museum_gallery.h"
#include "museum_visitor.h"
#include "museum_entrance.h"
#include "wardrobe_portal.h"
#include "wardrobe_presence.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <vector>
#include "input/keyboard.h"
#include "platform/host_time.h"
#include "video/gpu_present.h"

extern "C" void frame_interpolation_reset(void);
extern "C" ptrdiff_t xbox_GetMemoryOffset(void);
extern "C" int recomp_jason_arcade;
extern "C" void xbox_FramebufferSetOverlay(void (*paint)(uint32_t *, unsigned, unsigned));
extern "C" unsigned xbox_FramebufferDesktopActivity(void);
extern "C" unsigned xbox_FramebufferDesktopButtonPresses(void);
extern "C" void xbox_FramebufferControllerCursor(int controller);
extern "C" unsigned xbox_FramebufferClientExtent(void);
extern "C" unsigned xbox_FramebufferTakeLeftClick(void);
extern "C" unsigned xbox_FramebufferNextMenuKey(void);
extern "C" void xbox_FramebufferMenuKeys(int);

namespace {
struct ResolutionPreset { unsigned height; const char *label; };
constexpr ResolutionPreset resolutions[] = {
    {480,"Original (4:3)"}, {720,"720p"}, {1080,"1080p"}, {1440,"1440p"}, {2160,"4K"}
};
constexpr unsigned rates[] = {30, 60, 90, 120, 240};
unsigned nearestRateIndex(int fps) {
    const auto closest = std::min_element(std::begin(rates), std::end(rates), [fps](unsigned a, unsigned b) {
        return std::abs(int(a) - fps) < std::abs(int(b) - fps);
    });
    return unsigned(closest - std::begin(rates));
}
enum class Page { costumes, map, achievements, spells, codes };
namespace magazine { extern XBOX_GAMEPAD physical; }
constexpr const wchar_t *outfits[] = {L"Original Ash", L"Medieval Ash", L"Deadite Ash", L"Ashley K. Williams", L"Crystal Lake Ash", L"Elm Street Ash", L"S-Mart Ash",
                                     L"The King", L"Presidential Ash", L"Latverian Ash", L"Hail to the King Ash"};
constexpr const wchar_t *outfitDescriptions[] = {
    L"Blue work shirt, leather harness, and enough bad luck to fill the Necronomicon. Just another shift for Ash.",
    L"A hero from another time, armed with medieval steel and an attitude that never goes out of style. Hail to the king, baby!",
    L"The shirt is Ash's. So is the chainsaw. That grin belongs to something else. Dead by dawn!",
    L"Ashley K. Williams has a boomstick, a chainsaw, and a whole other world of Deadites to deal with.",
    L"Half of Jason's hockey mask is still back at Crystal Lake. Ash wears the half his boomstick missed.",
    L"Freddy wants his fedora back. Ash hung the glove on his belt and told him he'd sleep on it.",
    L"Ash is back on the clock in Housewares. For assistance with a Deadite, please stand behind the yellow line.",
    L"Rhinestones, a red sash and two gold guitars on the cape. Housewares is putting on one hell of a show.",
    L"Stars on one shoulder, a red tie and polished black shoes. The candidate from Housewares would like your vote.",
    L"Ash swiped the armor, kept the cape and ditched the mask. Why cover up a chin like that?",
    L"Two trips through hell and all Ash got was this lousy crown. And a gold chainsaw. And a gold boomstick.",
};
static_assert(std::size(outfits) == ASH_COSTUME_COUNT && std::size(outfitDescriptions) == ASH_COSTUME_COUNT);
std::wstring costumeRequirement(AshCostume outfit, const achievements::CostumeProgress &progress) {
    switch (outfit) {
    case ASH_MEDIEVAL: return L"Defeat Nathaniel Payne to reach Colonial Dearborn.";
    case ASH_ROYAL: return L"Complete New Game+ to unlock this outfit and its museum display.";
    case ASH_DOOM: return L"Defeat Eldridge in the Civil War Showdown.";
    case ASH_DEADITE: return L"Clear all five Arcade challenges in one area at any rank.\nBest area  " +
                            std::to_wstring(progress.bestAreaClears) + L" / 5";
    case ASH_ASHLEY_K: return L"Complete Story Mode once.";
    case ASH_CRYSTAL_LAKE: return L"Take a trip to Crystal Lake";
    case ASH_ELM_STREET: return progress.storyCleared ? L"Defeat all three bosses in one Boss Rush."
                                                     : L"Finish Story Mode to open Boss Rush.\nThen beat all three bosses in one run.";
    case ASH_S_MART: return L"Earn One Tough S-Mart Clerk by maxing out Ash's health capacity in Story Mode.";
    case ASH_THE_KING: return L"Earn an A rank on Stunning Performance in Colonial Dearborn Arcade (stage 2).";
    case ASH_PRESIDENTIAL: return L"Clear one Arcade challenge in each of the six areas, at any rank.\nAreas won  " +
                                 std::to_wstring(progress.areasCleared) + L" / 6";
    default: return {};
    }
}
enum class Move { none, recall, start, station };
using Point = std::array<float, 3>;
std::atomic<unsigned> cheats{0}, resolution{2}, frameRate{1};
std::atomic<bool> fillMovies{false};
// The town backdrops and visibility sectors were authored for the original lens.
constexpr int minFovOffset = -10, maxFovOffset = 6;
std::atomic<int> fovOffset{0};
constexpr int minSubtitlePercent=75, maxSubtitlePercent=200, subtitleStep=25;
std::atomic<int> subtitlePercent{100};
constexpr std::array<int,5> textureFilterLevels{1,2,4,8,16};
constexpr int defaultTextureFilter = 8;
std::atomic<int> textureFilter{defaultTextureFilter};
std::atomic<bool> antialias{true}, reflections{true};
// The retail font maps these characters to its colored face buttons, analog
// stick and direction arrows. Menu navigation and measurement use the same font.
constexpr const char *buttons[] = {"[", "{", "}", "]", "\x11", "\x12", "\x13", "\x14",
    "\x17 \x1e", "\x17 \x1f", "\x17 \x1d", "\x17 \x1c", "\x15 Start", "\x16 Back", "@ Left click", "@ Right click"};
static_assert(std::size(buttons) == CONTROLLER_BUTTONS);
constexpr wchar_t defaultMap[] = L"0123456789ABCDEF";
std::wstring buttonMap = defaultMap;
bool swapSticks = false;
int museumExhibit;
constexpr bool originalInvertX = true, originalInvertY = true;
std::atomic<bool> invertCameraX{originalInvertX}, invertCameraY{originalInvertY};
std::atomic<int> menuShortcut{0};
// A reference page opened during play uses the stationary world branch.
// A map selected from Pause still belongs to the native menu.
std::atomic<bool> quickReference{false};
std::atomic<int> nativeMenuInput{0};
thread_local bool mappedStickChord = false;
unsigned sourceButton(int logical) {
    return static_cast<unsigned>(std::wcschr(defaultMap, buttonMap[logical]) - defaultMap);
}
int masterLevel = 255;
bool muted = false;
std::atomic<bool> ashleyVoice{true};
GameAudioDevice activeDevice{L"", L"System default", L""};
std::wstring settingsPath, savedDeviceId;
std::atomic<bool> visible{false};
std::atomic<bool> enhancedArt{true}, showCostumes{true};
// Keep the existing master key so older profiles retain their global choice.
constexpr wchar_t lightingKey[] = L"EnhancedWorldLighting";
std::atomic<bool> enhancedLighting{true};
std::atomic<AshCostume> equippedAsh{ASH_ORIGINAL};
int extraCostumes = 0;
std::mutex guard;
Page page = Page::costumes;
enum class AchievementFilter { all, locked, unlocked };
constexpr const wchar_t *filterNames[] = {L"All", L"Locked", L"Unlocked"};
AchievementFilter achievementFilter = AchievementFilter::all;

bool matchesFilter(bool unlocked) {
    return achievementFilter == AchievementFilter::all ||
           unlocked == (achievementFilter == AchievementFilter::unlocked);
}
int row = 0;
bool canResize = false, canPace = false, hasStart = false, hasMark = false, outskirts = false;
bool miniMap = false;
bool audioAway = true, gameAway = true;
GameMap gameMap;
bool waitForAcceptRelease = false;
bool waitForStickCenter = false;
uint32_t resumeActor = 0;
Point start{}, mark{};
Move pending = Move::none;
uint64_t lastPlayable = 0, previewStart = 0, mapInkStart = 0;
unsigned revision = 0;
std::atomic<bool> controllerHints{false};
int promptMode=PROMPT_AUTO;
int vibrationPreference=-1; // Missing key keeps the original profile's setting.
std::atomic<int> promptStyle{PAD_XBOX};
void updatePromptStyle() {
    int device=ed_pad_family();
    if (promptMode==PROMPT_XBOX) device=PAD_XBOX;
    if (promptMode==PROMPT_PS && device<PAD_DS4) device=PAD_DS4;
    if (device==PAD_NONE) device=PAD_XBOX;
    if (promptStyle.exchange(device)!=device) ++revision;
}
bool playStation() { return promptStyle.load()>=PAD_DS4; }
const wchar_t *auxButton(unsigned i) {
    if (playStation()) {
        if (i==12) return L"Options";
        if (i==13) return promptStyle.load()==PAD_DUALSENSE ? L"Create" : L"Share";
        return i==14 ? L"L3" : L"R3";
    }
    constexpr const wchar_t *names[]={L"Start",L"Back",L"LS",L"RS"};
    return names[i-12];
}
unsigned previousDesktopActivity = 0;
void setControllerHints(bool useController) {
    xbox_FramebufferControllerCursor(useController);
    if (controllerHints != useController) {
        controllerHints = useController;
        ++revision; // The pause map redraws only when its content changes.
    }
}

using gameplay::guest;
using gameplay::playerActor;
using gameplay::playerHasControl;
using gameplay::nativeNotebookOpen;
using gameplay::cinematicCameraActive;
bool playable() {
    return lastPlayable && xbox_HostNowNs() - lastPlayable < 180000000ull;
}
// The original campaign book is dispatched by the notebook loop after
// controller polling (0x3BFC0). Use its pending spell slot, leaving the
// active page, sounds and paging controls to the original game.
bool storySpellShortcut=false,closeStorySpell=false;
bool requestStorySpell() {
    if (survival_active() || boss_rush_active() || story_museum_active() ||
        !(*guest<unsigned>(0x1634bf8)&0x80u) || (*guest<unsigned>(0x165a08c)&1u) ||
        *guest<unsigned>(0x163d210)) return false;
    auto &pendingSpell=*guest<int32_t>(0x163d374);
    if (pendingSpell>=0 || *guest<int16_t>(0x163d378)>=0) return true;
    for (int i=0;i<12;++i) {
        if (*guest<unsigned>(0x16041e4+4*i)==1) {
            pendingSpell=i;
            closeStorySpell=false;
            storySpellShortcut=true;
            return true;
        }
    }
    // Without a learned spell the native viewer has no valid page.
    return false;
}
enum class PortalPhase { idle, choosing, changing };
struct StageWardrobe {
    wardrobe::Presence presence;
    PortalPhase phase = PortalPhase::idle;
    const Point *floor = nullptr;
    uint32_t owner = 0;
    AshCostume target = ASH_ORIGINAL;
    float elapsed = 0, clock = 0;
    bool inReach = false, swapped = false;
} portal;
std::atomic<bool> vortexVisible{false}, wardrobeHoldsWorld{false};
constexpr float yankAt=.18f, pullEnd=.85f, revealAt=1.07f, landAt=1.94f, releaseAt=2.32f;

void endPortal() {
    if (portal.phase == PortalPhase::choosing) { visible.store(false); ++revision; }
    portal.phase=PortalPhase::idle;
    portal.owner=0;
    portal.elapsed=0;
    portal.swapped=false;
    wardrobeHoldsWorld.store(false);
}
float effectsVolume() { return std::min(1.f,*guest<uint8_t>(0x163c6f8)/254.f); }
float musicVolume() { return std::min(1.f,*guest<uint8_t>(0x163c6f9)/254.f); }
void wear(AshCostume costume) {
    if (recomp_use_ashley_voice(costume)) recomp_prepare_ashley_voice();
    equippedAsh.store(costume);
}
float smoothFraction(float x) {
    x=std::min(1.f,std::max(0.f,x));
    return x*x*(3.f-2.f*x);
}
float vortexPull() {
    if (portal.phase!=PortalPhase::changing) return 0;
    if (portal.elapsed<revealAt) return smoothFraction((portal.elapsed-.09f)/(pullEnd-.09f));
    return 1.f-smoothFraction((portal.elapsed-revealAt)/(landAt-revealAt));
}
float motionBeat(float time,float start,float peak,float end) {
    return smoothFraction((time-start)/(peak-start))*(1.f-smoothFraction((time-peak)/(end-peak)));
}
void updatePortal(uint32_t actor, float step) {
    const char *path=guest<char>(0x163e5a0);
    const Point *floor=showCostumes && !survival_active() && !boss_rush_active() && !story_museum_active() && (*guest<unsigned>(0x1634bf8)&0x80u)
        ? wardrobe::entrance(path) : nullptr;
    const bool ready=floor && playerHasControl(actor) && !cinematicCameraActive() &&
        *guest<uint32_t>(0x16d5d0)==1 && *guest<int16_t>(actor+0x110)>0 && !(*guest<uint8_t>(0x162c9a8)&8);
    if (portal.phase!=PortalPhase::idle && (!ready || floor!=portal.floor || actor!=portal.owner))
        endPortal();
    if (floor!=portal.floor) portal.presence={};
    portal.floor=floor;
    portal.inReach=false;
    if (!ready) { vortexVisible.store(false); return; }
    const float *feet=guest<float>(actor+0x98);
    const float dx=feet[0]-(*floor)[0], dz=feet[2]-(*floor)[2], dy=std::abs(feet[1]-(*floor)[1]);
    const float distance2=dx*dx+dz*dz;
    const float dt=std::min(.1f,std::max(0.f,step/30.f));
    portal.presence.advance(distance2,dy,dt);
    vortexVisible.store(portal.presence.progress>0.f && portal.phase!=PortalPhase::choosing);
    portal.inReach=distance2<15.f*15.f && dy<5.f && portal.presence.progress>=.5f;
    portal.clock=std::fmod(portal.clock+dt,62.831853f);
    if (portal.phase!=PortalPhase::changing) return;
    const float previous=portal.elapsed;
    portal.elapsed+=dt;
    if (previous<yankAt && portal.elapsed>=yankAt)
        game_audio_portal_yell(equippedAsh.load(),effectsVolume());
    if (!portal.swapped && portal.elapsed>=pullEnd) {
        wear(portal.target);
        portal.swapped=true;
    }
    if (portal.elapsed>=releaseAt) {
        const auto costume=portal.target;
        endPortal();
        game_audio_play_costume(costume,effectsVolume());
    }
}
void filterGameplayPad(XBOX_GAMEPAD *pad) {
    std::lock_guard<std::mutex> lock(guard);
    // This filter sees the physical pad before keyboard and mouse are merged.
    // Count new presses and deliberate stick tilts, ignoring drift and releases.
    static uint32_t previousActivity = 0;
    uint32_t activity = pad->wButtons;
    for (unsigned i=0;i<8;++i)
        if (pad->bAnalogButtons[i]>30) activity |= 1u << (8+i);
    unsigned bit=16;
    for (int axis : {pad->sThumbLX,pad->sThumbLY,pad->sThumbRX,pad->sThumbRY}) {
        if (axis < -10000) activity |= 1u << bit;
        if (axis >  10000) activity |= 2u << bit;
        bit+=2;
    }
    if (activity & ~previousActivity) {
        // A newly sampled pad press supersedes desktop events already delivered
        // by the window. Desktop input arriving after this point wins the next poll.
        previousDesktopActivity = xbox_FramebufferDesktopActivity();
        setControllerHints(true);
    }
    previousActivity = activity;
    if (visible.load() && page==Page::codes) magazine::physical=*pad;
    constexpr unsigned chord = XBOX_GAMEPAD_LEFT_THUMB | XBOX_GAMEPAD_RIGHT_THUMB;
    mappedStickChord = false;
    // Cutscenes use the physical menu buttons, independent of combat
    // bindings. On return, drain them before an attack can be remapped.
    static bool releaseAccept=false,releaseStart=false;
    if (cinematicCameraActive()) {
        releaseAccept=pad->bAnalogButtons[XBOX_BUTTON_A]>30;
        releaseStart=(pad->wButtons & XBOX_GAMEPAD_START)!=0;
        return;
    }
    if (releaseAccept) {
        releaseAccept=pad->bAnalogButtons[XBOX_BUTTON_A]>30;
        pad->bAnalogButtons[XBOX_BUTTON_A]=0;
    }
    if (releaseStart) {
        releaseStart=(pad->wButtons & XBOX_GAMEPAD_START)!=0;
        pad->wButtons &= ~XBOX_GAMEPAD_START;
    }
    if (visible.load() || (!playable() && !story_museum_active()) || !playerHasControl(playerActor()) ||
        (pad->wButtons & chord) == chord) return;
    if (swapSticks && !museumExhibit) {
        std::swap(pad->sThumbLX,pad->sThumbRX);
        std::swap(pad->sThumbLY,pad->sThumbRY);
    }
    // Museum plaques use the menu's A/B convention, independently of combat bindings.
    if (buttonMap == defaultMap || story_museum_active()) return;
    XBOX_GAMEPAD raw = *pad;
    pad->wButtons &= ~0xffu;
    for (int i=0; i<16; ++i) {
        unsigned source = sourceButton(i);
        unsigned pressure = source < 8 ? raw.bAnalogButtons[source] :
                            (raw.wButtons & (1u << (source-8))) ? 255 : 0;
        if (i<8) pad->bAnalogButtons[i] = static_cast<BYTE>(pressure);
        else if (pressure>30) pad->wButtons |= static_cast<WORD>(1u << (i-8));
    }
    mappedStickChord = (pad->wButtons & chord) == chord;
}
void saveSetting(const wchar_t *key, const std::wstring &value) {
    if (!settingsPath.empty())
        WritePrivateProfileStringW(L"Groovy", key, value.c_str(), settingsPath.c_str());
}

void setSwitch(std::atomic<bool> &setting, const wchar_t *key, bool value) {
    setting.store(value);
    saveSetting(key, value ? L"1" : L"0");
}
// The launcher reads the same Groovy keys. A preset changes image quality,
// leaving frame limits, display mode, camera and accessibility independent.
enum { qualityHeight, qualityLighting, qualityAA, qualityFilter, qualityReflections, qualityArt, qualityCount };
using GraphicsValues=std::array<int,qualityCount>;
constexpr const wchar_t *qualityKeys[]={L"RenderHeight",lightingKey,L"AntiAliasing",
                                      L"TextureFiltering",L"Reflections",L"EnhancedArt"};
constexpr GraphicsValues graphicsProfiles[]={
    {{ 480,0,0, 1,0,0}}, // Original
    {{ 720,0,0, 2,0,0}}, // Low
    {{1080,1,1, 8,1,1}}, // Balanced
    {{2160,1,1,16,1,1}}  // Ultra
};
constexpr int customProfile=int(std::size(graphicsProfiles));
constexpr const char *profileNames[]={"Original","Low","Balanced","Ultra","Custom"};
static_assert(std::size(qualityKeys)==qualityCount && std::size(profileNames)==customProfile+1);
std::atomic<int> graphicsProfile{2};
GraphicsValues customGraphics=graphicsProfiles[2];

GraphicsValues graphicsValues() {
    return {{int(resolutions[resolution.load()].height),enhancedLighting.load(),antialias.load(),
             textureFilter.load(),reflections.load(),enhancedArt.load()}};
}

void loadGraphicsProfile() {
    const auto current=graphicsValues();
    int preset=int(GetPrivateProfileIntW(L"Groovy",L"GraphicsPreset",-1,settingsPath.c_str()));
    if (preset<0 || preset>customProfile) {
        const auto match=std::find(std::begin(graphicsProfiles),std::end(graphicsProfiles),current);
        preset=int(match-std::begin(graphicsProfiles));
    }
    if (preset!=customProfile && current!=graphicsProfiles[preset]) preset=customProfile;
    graphicsProfile=preset;
    customGraphics=current;
    if (preset==customProfile) return;
    GraphicsValues saved{};
    for (int i=0;i<qualityCount;++i) {
        const auto key=std::wstring(L"Custom")+qualityKeys[i];
        const int value=int(GetPrivateProfileIntW(L"Groovy",key.c_str(),-1,settingsPath.c_str()));
        if (i==qualityHeight) {
            if (std::none_of(std::begin(resolutions),std::end(resolutions),
                    [value](const ResolutionPreset &r) {return int(r.height)==value;})) return;
        } else if (i==qualityFilter) {
            if (std::find(textureFilterLevels.begin(),textureFilterLevels.end(),value)==textureFilterLevels.end()) return;
        } else if (value!=0 && value!=1) return;
        saved[i]=value;
    }
    customGraphics=saved;
}

void setRenderResolution(unsigned index) {
    resolution=index;
    const unsigned height=resolutions[index].height;
    saveSetting(L"RenderHeight",std::to_wstring(height));
    const bool wide=height!=480;
    *guest<uint32_t>(0x163c6e8)=wide;
    auto &flags=*guest<uint32_t>(0x163d224);
    flags=wide ? flags | 0x20000u : flags & ~0x20000u;
}

void manualGraphics() {
    // While Custom is active the ordinary settings are its saved values.
    // Snapshot them separately only when leaving Custom for a named preset.
    customGraphics=graphicsValues();
    if (graphicsProfile.exchange(customProfile)!=customProfile)
        saveSetting(L"GraphicsPreset",std::to_wstring(customProfile));
}

void selectGraphicsProfile(int next) {
    if (graphicsProfile.load()==customProfile) {
        customGraphics=graphicsValues();
        for (int i=0;i<qualityCount;++i)
            saveSetting((std::wstring(L"Custom")+qualityKeys[i]).c_str(),std::to_wstring(customGraphics[i]));
    }
    const auto &values=next==customProfile ? customGraphics : graphicsProfiles[next];
    for (unsigned i=0;i<std::size(resolutions);++i)
        if (int(resolutions[i].height)==values[qualityHeight]) {setRenderResolution(i);break;}
    enhancedLighting=values[qualityLighting]!=0;
    antialias=values[qualityAA]!=0;
    textureFilter=values[qualityFilter];
    reflections=values[qualityReflections]!=0;
    enhancedArt=values[qualityArt]!=0;
    for (int i=1;i<qualityCount;++i) saveSetting(qualityKeys[i],std::to_wstring(values[i]));
    graphicsProfile=next;
    saveSetting(L"GraphicsPreset",std::to_wstring(next));
}

void toggleLighting() {
    setSwitch(enhancedLighting,lightingKey,!enhancedLighting.load());
    manualGraphics();
}

void readSettings(const wchar_t *settingsDirectory) {
    const wchar_t *overridePath = settingsDirectory ? settingsDirectory : _wgetenv(L"RECOMP_SAVE_DIR");
    const wchar_t *local = _wgetenv(L"LOCALAPPDATA");
    if (!(overridePath && *overridePath) && !local) return;
    std::wstring directory = overridePath && *overridePath ? overridePath : std::wstring(local) + L"\\xboxrecomp";
    CreateDirectoryW(directory.c_str(), nullptr);
    achievements_init(directory.c_str());
    survival_init(directory.c_str());
    story_init(directory.c_str());
    settingsPath = directory + L"\\EvilDead-Groovy.ini";
    auto integer = [](const wchar_t *key, int fallback, int low, int high) {
        int value = static_cast<int>(GetPrivateProfileIntW(L"Groovy", key, fallback, settingsPath.c_str()));
        return value >= low && value <= high ? value : fallback;
    };
    const int vsync = integer(L"VSync",-1,0,1);
    xbox_FramebufferConfigureWindowMode(integer(L"WindowMode",-1,FB_WINDOWED,FB_FULLSCREEN),
        [](int mode) { saveSetting(L"WindowMode",std::to_wstring(mode)); });
    const int savedRate = integer(L"FrameRate", 60, 30, 240);
    const unsigned rateIndex = nearestRateIndex(savedRate);
    frameRate.store(rateIndex);
    if (int(rates[rateIndex]) != savedRate)
        saveSetting(L"FrameRate", std::to_wstring(rates[rateIndex]));
    if (vsync >= 0 && !std::getenv("RECOMP_PRESENT_VSYNC"))
        _putenv_s("RECOMP_PRESENT_VSYNC",vsync ? "1" : "0");
    enhancedArt = integer(L"EnhancedArt",1,0,1) != 0;
    showCostumes = integer(L"ShowCostumes",1,0,1) != 0;
    enhancedLighting = integer(lightingKey,1,0,1) != 0;
    miniMap = integer(L"MiniMap",0,0,1) != 0;
    fovOffset.store(integer(L"FovOffset",0,minFovOffset,maxFovOffset));
    const int savedSubtitle=integer(L"SubtitleScale",100,minSubtitlePercent,maxSubtitlePercent);
    subtitlePercent=(savedSubtitle+subtitleStep/2)/subtitleStep*subtitleStep;
    antialias.store(integer(L"AntiAliasing",1,0,1) != 0);
    const int filtering = integer(L"TextureFiltering",defaultTextureFilter,1,16);
    textureFilter = std::find(textureFilterLevels.begin(),textureFilterLevels.end(),filtering) != textureFilterLevels.end()
                    ? filtering : defaultTextureFilter;
    reflections.store(integer(L"Reflections",1,0,1) != 0);
    promptMode = integer(L"ButtonPrompts",PROMPT_AUTO,PROMPT_AUTO,PROMPT_PS);
    vibrationPreference = integer(L"Vibration",-1,0,1);
    updatePromptStyle();
    swapSticks = integer(L"SwapSticks",0,0,1) != 0;
    invertCameraX = integer(L"InvertCameraX",originalInvertX,0,1) != 0;
    invertCameraY = integer(L"InvertCameraY",originalInvertY,0,1) != 0;
    wchar_t mapping[32]{};
    GetPrivateProfileStringW(L"Groovy",L"ButtonMap",defaultMap,mapping,32,settingsPath.c_str());
    std::wstring sorted(mapping);
    std::sort(sorted.begin(),sorted.end());
    if (sorted == defaultMap) buttonMap = mapping;
    const int legacyVolume = integer(L"MasterVolume",100,0,100);
    masterLevel = integer(L"MasterLevel",(legacyVolume*255 + 50)/100,0,255);
    muted = integer(L"Mute",0,0,1) != 0;
    ashleyVoice = integer(L"AshleyVoice",1,0,1) != 0;
    game_audio_volume(masterLevel / 255.f,muted);
    audioAway = integer(L"BackgroundAudio",1,0,1) != 0;
    gameAway = integer(L"BackgroundGameplay",1,0,1) != 0;
    game_focus_policy(audioAway,gameAway);
    // Width-only profiles were 16:9. Keep former 540p/900p players on an HD preset.
    const int oldWidth = integer(L"RenderWidth",1920,960,3840);
    int height = integer(L"RenderHeight",0,480,2160);
    if (!height) height = oldWidth <= 1280 ? 720 : oldWidth <= 1920 ? 1080 : oldWidth <= 2560 ? 1440 : 2160;
    for (unsigned i=0; i<std::size(resolutions); ++i)
        if (resolutions[i].height == height) resolution.store(i);
    loadGraphicsProfile();
    fillMovies.store(integer(L"FillMovies",0,0,1) != 0);
    wchar_t id[1024]{};
    GetPrivateProfileStringW(L"Groovy",L"OutputDevice",L"",id,static_cast<DWORD>(std::size(id)),settingsPath.c_str());
    savedDeviceId = id;
}
void restoreOutput() {
    if (savedDeviceId.empty()) return;
    for (const auto &device : game_audio_devices()) {
        if (device.id == savedDeviceId && game_audio_select(device)) {
            activeDevice = device;
            break;
        }
    }
    savedDeviceId.clear();
}
int rows() {
    if (page == Page::achievements) {
        if (achievementFilter == AchievementFilter::all) return achievements::count;
        int unlocked = static_cast<int>(achievements::unlocked().count());
        return achievementFilter == AchievementFilter::unlocked ? unlocked : achievements::count - unlocked;
    }
    return page == Page::costumes ? static_cast<int>(std::size(outfits)) : 1;
}
void changePage(Page next, int selected) {
    if (next == Page::costumes) previewStart = xbox_HostNowNs();
    if (next == Page::map) mapInkStart = 0;
    page = next;
    row = selected;
}
void cycleAchievementFilter(int direction) {
    constexpr int count = static_cast<int>(std::size(filterNames));
    achievementFilter = static_cast<AchievementFilter>((static_cast<int>(achievementFilter) + direction + count) % count);
    row = 0;
}
void choose() {
    if (page == Page::costumes && row >= 0 && row <= extraCostumes && achievements::costumeProgress().available.test(row)) {
        const auto costume = static_cast<AshCostume>(row);
        if (portal.phase==PortalPhase::choosing) {
            if (costume==equippedAsh.load()) { endPortal(); return; }
            portal.target=costume;
            portal.elapsed=0;
            portal.phase=PortalPhase::changing;
            visible.store(false);
            vortexVisible.store(true);
            frame_interpolation_reset();
            game_audio_portal_swell(effectsVolume());
        } else {
            wear(costume);
            game_audio_play_costume(costume,effectsVolume());
        }
    }
}

// The framebuffer thread owns this small cached DIB. The game only publishes
// menu state. Compositing here keeps the overlay out of Xbox textures and saves.
struct CostumeView {
    int selected, lastModel;
    AshCostume equipped;
    bool gamepad;
    unsigned revision;
    uint64_t started;
    achievements::CostumeProgress progress;
};

struct Panel {
    HDC dc{};
    HBITMAP bitmap{};
    HGDIOBJ previous{};
    uint32_t *bits{};
    HFONT title{}, normal{}, small{}, mapTitle{}, handwriting{}, mapHeading{}, mapHand{}, marginHand{}, journalTitle{}, journalBody{}, buttonFace{};
    std::bitset<achievements::count> drawnAchievements;
    int w{}, h{}, scaleWidth{};
    unsigned version{};
    uint64_t fogFrame{};
    RECT shoppingArea{};
    std::vector<uint32_t> shoppingPaper, previewBackdrop;
    int shoppingX{}, shoppingWidth{}, shoppingStep{-1};
    bool current{};
    void reset() {
        if (dc && previous) SelectObject(dc, previous);
        if (dc) DeleteDC(dc);
        if (bitmap) DeleteObject(bitmap);
        for (auto font : {title, normal, small, mapTitle, handwriting, mapHeading, mapHand, marginHand, journalTitle, journalBody, buttonFace}) if (font) DeleteObject(font);
        dc = nullptr; bitmap = nullptr; previous = nullptr;
        title = normal = small = mapTitle = handwriting = mapHeading = mapHand = marginHand = journalTitle = journalBody = buttonFace = nullptr; bits = nullptr; current = false;
    }
    ~Panel() { reset(); }
    int px(int n) const { return MulDiv(n, scaleWidth, 432); }
    HFONT font(int size, int weight,const wchar_t *family=L"Georgia",int angle=0) {
        return CreateFontW(-px(size),0,angle,angle,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,family);
    }
    bool resize(int width, int designHeight=0, int referenceWidth=0) {
        if (!referenceWidth) referenceWidth=width;
        int height=MulDiv(designHeight ? designHeight : page==Page::map ? 349 : 389,referenceWidth,432);
        if (dc && w == width && h==height && referenceWidth==scaleWidth) return true;
        reset(); w = width; h = height; scaleWidth=referenceWidth;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = w; info.bmiHeader.biHeight = -h;
        info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32;
        dc = CreateCompatibleDC(nullptr);
        if (dc) bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, reinterpret_cast<void **>(&bits), nullptr, 0);
        if (!bitmap) { reset(); return false; }
        previous = SelectObject(dc, bitmap);
        title = font(27, FW_SEMIBOLD); normal = font(19, FW_MEDIUM); small = font(14, FW_NORMAL);
        mapTitle=font(22,FW_BOLD,L"Segoe Print");
        handwriting=font(12,FW_NORMAL,L"Segoe Print");
        mapHeading=font(24,FW_SEMIBOLD,L"Ink Free");
        mapHand=font(14,FW_SEMIBOLD,L"Ink Free");
        marginHand=font(13,FW_SEMIBOLD,L"Ink Free");
        journalTitle=font(28,FW_BOLD,L"Segoe Print");
        journalBody=font(16,FW_NORMAL);
        buttonFace=font(11,FW_BOLD,L"Segoe UI");
        SetBkMode(dc, TRANSPARENT);
        return true;
    }
    void rect(int x, int y, int right, int bottom, COLORREF color) {
        RECT r{px(x),px(y),px(right),px(bottom)};
        SetDCBrushColor(dc,color); FillRect(dc,&r,(HBRUSH)GetStockObject(DC_BRUSH));
    }
    void label(const wchar_t *s, int x, int y, int right, int height, HFONT f, COLORREF c, UINT align = DT_LEFT) {
        RECT r{px(x),px(y),px(right),px(y+height)};
        SelectObject(dc,f);
        UINT flags = DT_NOPREFIX | align;
        if (!(align & DT_WORDBREAK)) flags |= DT_SINGLELINE | DT_VCENTER;
        OffsetRect(&r,px(1),px(1)); SetTextColor(dc,RGB(7,7,3)); DrawTextW(dc,s,-1,&r,flags);
        OffsetRect(&r,-px(1),-px(1)); SetTextColor(dc,c); DrawTextW(dc,s,-1,&r,flags);
    }
    bool art(DebugArt id, int x, int y, int wide, int tall) {
        return draw_debug_art(id,dc,px(x),px(y),px(wide),px(tall));
    }
    // Mirrored shoulder and trigger caps for the notebook controls.
    void shoulder(int button, int x, int centerY) {
        const bool trigger=button==XBOX_BUTTON_LTRIGGER || button==XBOX_BUTTON_RTRIGGER;
        const bool right=button==XBOX_BUTTON_WHITE || button==XBOX_BUTTON_RTRIGGER;
        const int y=centerY-(trigger ? 11 : 9);
        auto point = [&](int u, int v) -> POINT { return {px(x + (right ? 29-u : u)), px(y+v)}; };
        POINT shell[] = {point(0,11),point(3,4),point(8,1),point(26,1),point(29,4),
                         point(29,14),point(trigger ? 22 : 26,trigger ? 22 : 18),point(trigger ? 7 : 3,trigger ? 20 : 18),point(0,16)};
        POINT face[] = {point(2,11),point(5,5),point(9,3),point(26,3),point(27,5),
                        point(27,13),point(trigger ? 21 : 25,trigger ? 18 : 15),point(trigger ? 8 : 3,trigger ? 16 : 15),point(2,14)};
        const auto pen=SelectObject(dc,GetStockObject(DC_PEN));
        const auto brush=SelectObject(dc,GetStockObject(DC_BRUSH));
        SetDCPenColor(dc,RGB(30,32,29)); SetDCBrushColor(dc,RGB(72,74,65));
        Polygon(dc,shell,static_cast<int>(std::size(shell)));
        SetDCPenColor(dc,RGB(226,226,206)); SetDCBrushColor(dc,RGB(205,207,193));
        Polygon(dc,face,static_cast<int>(std::size(face)));
        SelectObject(dc,brush); SelectObject(dc,pen);
        const int inset = right ? 3 : 5; // Center the letters within the flat part of each cap.
        const wchar_t *glyph = playStation() ? (trigger ? (right ? L"R2" : L"L2") : (right ? L"R1" : L"L1")) :
                                      (trigger ? (right ? L"RT" : L"LT") : (right ? L"RB" : L"LB"));
        ink(glyph,x+inset,y+(trigger ? 3 : 2),x+inset+21,y+(trigger ? 17 : 16),buttonFace,RGB(26,28,25),DT_CENTER);
    }
    void padSymbol(int x,int y,int side,bool start) {
        const int saved=SaveDC(dc);
        SelectObject(dc,GetStockObject(NULL_PEN));SelectObject(dc,GetStockObject(DC_BRUSH));
        auto at=[&](int u,int v)->POINT {
            return {px(x)+MulDiv(u,px(side),48),px(y)+MulDiv(v,px(side),48)};
        };
        for (int inset:{0,3}) {
            SetDCBrushColor(dc,inset?RGB(220,217,196):RGB(51,48,42));
            if(start) {
                POINT a=at(inset,8+inset),b=at(48-inset,40-inset);
                const int radius=MulDiv(14,px(side),48);
                RoundRect(dc,a.x,a.y,b.x,b.y,radius,radius);
            }
            else {
                int a=1+inset,b=15+inset,c=33-inset,d=47-inset;
                POINT cross[]={at(b,a),at(c,a),at(c,b),at(d,b),at(d,c),at(c,c),
                    at(c,d),at(b,d),at(b,c),at(a,c),at(a,b),at(b,b)};
                Polygon(dc,cross,12);
            }
        }
        SetDCBrushColor(dc,RGB(46,45,36));
        if(start) {
            if (playStation()) {
                // Rectangle with a null pen drops a scanline, so use
                // filled strips of equal thickness even at native 480p.
                const int thick=std::max(1,MulDiv(3,px(side),48));
                const int spacing=std::max(thick+1,MulDiv(7,px(side),48));
                const int mid=at(24,24).y-thick/2;
                for (int row : {-1,0,1}) {
                    const int top=mid+row*spacing;
                    RECT strip{at(14,0).x,top,at(34,0).x,top+thick};
                    FillRect(dc,&strip,(HBRUSH)GetStockObject(DC_BRUSH));
                }
            } else {
                POINT tri[]={at(16,16),at(33,24),at(16,32)};Polygon(dc,tri,3);
            }
        } else for(int j:{-1,1}) {
            POINT a[]={at(24,24+j*18),at(19,24+j*11),at(29,24+j*11)};
            POINT b[]={at(24+j*18,24),at(24+j*11,19),at(24+j*11,29)};
            Polygon(dc,a,3);Polygon(dc,b,3);
        }
        RestoreDC(dc,saved);
    }
    // Recover coverage for both retail RGBA sprites and GDI icons.
    template<class Paint> void capture(std::vector<uint32_t> &caption, Paint paint) {
        std::fill_n(bits,w*h,0);
        paint(); GdiFlush();
        caption.assign(bits,bits+w*h);
        std::fill_n(bits,w*h,0xffffff);
        paint(); GdiFlush();
        for (size_t i=0;i<caption.size();++i) {
            const int coverage=255-int(bits[i]&255)+int(caption[i]&255);
            caption[i]=(caption[i]&0xffffff)|(uint32_t(std::max(0,std::min(255,coverage)))<<24);
        }
    }
    void composite(uint32_t *pixels,int width,int height,int left,int top,
                   const std::vector<uint32_t> &caption,unsigned opacity) const {
        const int shade=std::max(1,px(2));
        if (left<0 || top<0 || left+w+shade>width || top+h+shade>height || caption.size()!=size_t(w*h)) return;
        for (bool shadow : {true,false}) {
            const int bias=shadow ? shade : 0;
            for (int y=0;y<h;++y) {
                auto *dst=pixels+size_t(top+bias+y)*width+left+bias;
                for (int x=0;x<w;++x) {
                    const uint32_t src=caption[y*w+x], alpha=((src>>24)*opacity+128)>>8;
                    if (!alpha) continue;
                    const uint32_t keep=255-(shadow ? alpha*4/5 : alpha), back=dst[x];
                    const uint32_t dim=((((back>>16)&255)*keep/255)<<16)|
                        ((((back>>8)&255)*keep/255)<<8)|((back&255)*keep/255);
                    const uint32_t ink=(((src&0xff00ffu)*opacity>>8)&0xff00ffu)|
                                       (((src&0xff00u)*opacity>>8)&0xff00u);
                    dst[x]=(back&0xff000000)|((shadow ? 0 : ink)+dim);
                }
            }
        }
    }
    void keycap(const wchar_t *name,int x,int centerY,int width,int height=16) {
        draw_keycap(dc,name,px(x),px(centerY-height/2),px(x+width),px(centerY+height/2));
    }
    void museumText(const MuseumExhibit &info,float &scroll,float &limit) {
        // Measure in the actual panel font. Font metrics and line breaks
        // differ by resolution. Keep the title, model and controls fixed.
        constexpr int top=232, bottom=323, left=21, right=407;
        auto height=[&](const std::wstring &text,HFONT face) {
            if (text.empty()) return 0;
            RECT r{px(left),0,px(right),0};
            SelectObject(dc,face);
            DrawTextW(dc,text.c_str(),-1,&r,DT_NOPREFIX|DT_WORDBREAK|DT_CALCRECT);
            return int((r.bottom*432+scaleWidth-1)/scaleWidth)+1;
        };
        const int body=height(info.description,small), origin=height(info.origin,buttonFace);
        const int stats=height(info.stats,buttonFace);
        const int detailY=body+(origin || stats ? 4 : 0);
        const int statsY=detailY+origin+(origin && stats ? 2 : 0);
        const int content=statsY+stats;
        limit=float(std::max(0,content-(bottom-top)));
        scroll=std::min(scroll,limit);
        const int saved=SaveDC(dc);
        IntersectClipRect(dc,px(left),px(top),px(right+1),px(bottom));
        const int y=top-int(std::lround(scroll));
        label(info.description.c_str(),left,y,right,body,small,RGB(235,226,203),DT_WORDBREAK);
        if (origin) label(info.origin.c_str(),left,y+detailY,right,origin,buttonFace,RGB(222,203,154),DT_WORDBREAK);
        if (stats) label(info.stats.c_str(),left,y+statsY,right,stats,buttonFace,RGB(205,184,135),DT_WORDBREAK);
        RestoreDC(dc,saved);
        if (limit>0) {
            constexpr int track=bottom-top;
            const int thumb=std::max(10,track*track/content);
            const int start=top+int(std::lround((track-thumb)*scroll/limit));
            rect(412,top,414,bottom,RGB(75,75,55));
            rect(411,start,415,start+thumb,RGB(205,184,135));
        }
    }
    void museumFooter(bool gamepad,bool scrollable) {
        constexpr int y=342, gap=5;
        constexpr COLORREF cream=RGB(236,225,197);
        SelectObject(dc,small);
        auto widthOf=[&](const wchar_t *s) {
            SIZE size{};
            GetTextExtentPoint32W(dc,s,int(wcslen(s)),&size);
            return (size.cx*432+scaleWidth-1)/scaleWidth+1;
        };
        const int rotate=widthOf(L"Rotate"), back=widthOf(L"Back"), drag=widthOf(L"Drag");
        constexpr int key=15, step=17, arrows=3*step+key;
        const int rotateGlyph=gamepad ? 23 : 16+gap+drag+16+arrows;
        const int backGlyph=gamepad ? 18 : 25;
        const int scroll=widthOf(L"Scroll"), spacing=scrollable ? 13 : 22;
        const int scrollGroup=scrollable ? (gamepad ? 23 : 70)+gap+scroll+spacing : 0;
        int x=(432-(rotateGlyph+gap+rotate+spacing+scrollGroup+backGlyph+gap+back))/2;
        auto stick=[&](bool left) {
            if (art(DebugArt::stick,x,y-11,23,22))
                label(left ? L"L" : L"R",x+2,y-10,x+21,13,buttonFace,RGB(251,245,217),DT_CENTER);
            else keycap(left ? L"LS" : L"RS",x,y,23);
            x+=23;
        };
        if (gamepad) {
            stick(false);
        } else {
            const int saved=SaveDC(dc);
            SelectObject(dc,GetStockObject(DC_PEN)); SelectObject(dc,GetStockObject(DC_BRUSH));
            SetDCPenColor(dc,RGB(65,63,52)); SetDCBrushColor(dc,RGB(219,215,194));
            RoundRect(dc,px(x),px(y-10),px(x+16),px(y+10),px(12),px(11));
            IntersectClipRect(dc,px(x),px(y-10),px(x+8),px(y-1));
            SetDCBrushColor(dc,RGB(184,143,64));
            RoundRect(dc,px(x),px(y-10),px(x+16),px(y+10),px(12),px(11));
            RestoreDC(dc,saved);
            rect(x+7,y-9,x+8,y-1,RGB(65,63,52));
            rect(x+1,y-2,x+15,y-1,RGB(65,63,52));
            x+=16+gap;
            label(L"Drag",x,y-11,x+drag,22,small,cream); x+=drag;
            label(L"/",x,y-11,x+16,22,small,RGB(165,155,126),DT_CENTER); x+=16;
            for (const wchar_t *arrow:{L"←",L"↑",L"↓",L"→"}) {
                keycap(arrow,x,y,key); x+=step;
            }
            x-=step-key;
        }
        x+=gap;
        label(L"Rotate",x,y-11,x+rotate,22,small,cream);
        x+=rotate+spacing;
        if (scrollable) {
            if (gamepad) stick(true);
            else {
                keycap(L"PgUp",x,y,34); keycap(L"PgDn",x+36,y,34); x+=70;
            }
            x+=gap;
            label(L"Scroll",x,y-11,x+scroll,22,small,cream);
            x+=scroll+spacing;
        }
        if (gamepad) {
            if (!art(DebugArt::cancel,x,y-9,18,18)) keycap(L"B",x,y,18);
        } else keycap(L"Esc",x,y,25);
        x+=backGlyph+gap;
        label(L"Back",x,y-11,x+back,22,small,cream);
    }
    void drawFog(double seconds) {
        const int x = px(6), y = px(6), width = px(426)-x, height = px(383)-y;
        const int saved = SaveDC(dc);
        if (!saved) return;
        IntersectClipRect(dc,x,y,x+width,y+height);
        // Both copies cover the entire panel throughout their drift. Moving
        // them independently lets the wisps pass through one another.
        auto layer = [&](int overX, int overY, double phaseX, double phaseY, BYTE opacity) {
            int left = x - static_cast<int>(std::lround(overX*(1.0 + std::sin(phaseX))));
            int top = y - static_cast<int>(std::lround(overY*(1.0 + std::sin(phaseY))));
            draw_debug_art(DebugArt::fog,dc,left,top,width+2*overX,height+2*overY,opacity);
        };
        layer(px(74),px(31),seconds*.31,seconds*.19,255);
        layer(px(113),px(45),2.8+seconds*.23,1.4+seconds*.29,98);
        RestoreDC(dc,saved);
    }
    // Give the hand-drawn arrows a slight curve between their anchors.
    void penSweep(float x,float y,float end,float endY,float bow) {
        const float length=end-x, rise=endY-y;
        auto point=[&](float t,float offset) {
            return POINT{LONG(std::lround((x+t*length)*scaleWidth/432.f)),
                         LONG(std::lround((y+t*rise+offset)*scaleWidth/432.f))};
        };
        const POINT curve[]={point(0,0),point(.12f,-bow*.8f),point(.31f,bow*.8f),
            point(.48f,bow*.45f),point(.70f,bow*.15f),point(.89f,-bow),point(1,0)};
        PolyBezier(dc,curve,int(std::size(curve)));
    }
    notebook::Paper mapSheet() const {
        const int binding=px(30);
        return {bits+size_t(binding)*w,w,h-binding};
    }
    static uint32_t penRGB(COLORREF c) {
        return (GetRValue(c)<<16) | (GetGValue(c)<<8) | GetBValue(c);
    }
    float nibScale(HFONT f) const {
        const float size=f==mapHeading ? .75f : f==mapHand ? .46f : .42f;
        return size*scaleWidth/432.f;
    }
    // The notebook only contains letters and a few punctuation marks. Keep the
    // native handwriting around an unsupported character, such as a level number.
    float mapWriting(const wchar_t *text,HFONT f,COLORREF color,float x,float baseline,
                     bool draw,float progress=1.f) {
        const float scale=nibScale(f);
        const size_t length=std::wcslen(text);
        float width=0;
        if (draw) GdiFlush();
        for (size_t start=0,end;start<length;start=end) {
            const bool native=notebook::hasLetter(text[start]);
            end=start+1;
            while (end<length && notebook::hasLetter(text[end])==native) ++end;
            const size_t run=end-start;
            const float amount=std::min(1.f,std::max(0.f,(progress*length-start)/run));
            if (native) {
                if (draw) notebook::write(mapSheet(),text+start,run,x+width,baseline,scale,penRGB(color),amount);
                width+=notebook::measure(text+start,run)*scale;
            } else {
                SelectObject(dc,f);
                SIZE size{};
                GetTextExtentPoint32W(dc,text+start,int(run),&size);
                if (draw && amount>0) {
                    SetTextColor(dc,color);
                    const auto align=SetTextAlign(dc,TA_LEFT|TA_BASELINE|TA_NOUPDATECP);
                    TextOutW(dc,int(std::lround(x+width)),int(std::lround(baseline)),text+start,int(std::ceil(amount*run)));
                    SetTextAlign(dc,align);
                    GdiFlush();
                }
                width+=size.cx;
            }
        }
        return width;
    }
    int mapTextWidth(const wchar_t *text,HFONT f) {
        return int(std::ceil(mapWriting(text,f,0,0,0,false)));
    }
    void mapLabel(const wchar_t *text,int x,int centerY,HFONT f,COLORREF color) {
        mapWriting(text,f,color,float(x),centerY+11*nibScale(f),true);
    }
    void mapMark(unsigned variant,float from,float to,float y,float weight,COLORREF color,float progress=1.f) {
        const float units=scaleWidth/432.f;
        GdiFlush();
        if (!notebook::mark(mapSheet(),variant,from*units,to*units,y*units,weight*units,penRGB(color),progress)
            && progress>0) {
            const auto old=SelectObject(dc,GetStockObject(DC_PEN));
            SetDCPenColor(dc,color);
            penSweep(from,y+.4f,from+(to-from)*progress,y-.4f,.6f);
            SelectObject(dc,old);
            GdiFlush();
        }
    }
    static constexpr COLORREF marginInk=RGB(20,46,123);
    void mapScribbles(int extra) {
        if (!gameMap.ready()) return;
        const wchar_t *quip=gameMap.scribble();
        // Reserve the actual footprints of the marker caption and current
        // input prompt. The drawing and quip share the gap on the last rule.
        const int left=45+MulDiv(mapTextWidth(L"I'm here",mapHand),432,scaleWidth)+8;
        const int right=402+extra-MulDiv(mapTextWidth(L"Back",mapHand),432,scaleWidth)
                        -(controllerHints ? 16 : 25)-12;
        const int quipWidth=MulDiv(mapTextWidth(quip,marginHand),432,scaleWidth);
        const int gap=5, available=right-left-quipWidth-gap;
        const int drawingWidth=std::max(0,std::min(58,available));
        const int start=left+std::max(0,(available-drawingWidth)/2);
        GdiFlush();
        notebook::boomstickDoodle(mapSheet(),float(px(start)),float(px(302)),float(px(drawingWidth)),penRGB(marginInk));
        mapWriting(quip,marginHand,marginInk,float(px(start+drawingWidth+gap)),float(px(307)),true);
    }
    // Only this small patch of paper changes during the write-on. Keep the
    // roads, icons, landmarks and control prompt cached while the pen moves.
    void prepareShopping(int extra) {
        shoppingStep=-1;
        shoppingPaper.clear();
        if (!gameMap.ready()) return;
        shoppingWidth=MulDiv(mapTextWidth(L"More shells!",marginHand),432,scaleWidth);
        shoppingX=371+extra-shoppingWidth;
        if (24+MulDiv(mapTextWidth(gameMap.title(),mapHeading),432,scaleWidth)+10>=shoppingX) return;
        auto sheet=mapSheet();
        shoppingArea={std::max(0,px(shoppingX-4)),std::max(0,px(6)),
                      std::min(w,px(377+extra)),std::min(sheet.height,px(46))};
        const int width=shoppingArea.right-shoppingArea.left;
        if (width<=0 || shoppingArea.bottom<=shoppingArea.top) return;
        shoppingPaper.resize(size_t(width)*(shoppingArea.bottom-shoppingArea.top));
        GdiFlush();
        for (int y=shoppingArea.top;y<shoppingArea.bottom;++y)
            std::copy_n(sheet.pixels+size_t(y)*w+shoppingArea.left,width,
                        shoppingPaper.data()+size_t(y-shoppingArea.top)*width);
    }
    void animateShopping(int step) {
        if (step==shoppingStep || shoppingPaper.empty()) return;
        shoppingStep=step;
        const auto sheet=mapSheet();
        const int width=shoppingArea.right-shoppingArea.left;
        for (int y=shoppingArea.top;y<shoppingArea.bottom;++y)
            std::copy_n(shoppingPaper.data()+size_t(y-shoppingArea.top)*width,width,
                        sheet.pixels+size_t(y)*w+shoppingArea.left);
        POINT origin{};
        SetViewportOrgEx(dc,0,px(30),&origin);
        auto phase=[step](int first,int last){return std::min(1.f,std::max(0.f,float(step-first)/(last-first)));};
        const int milkX=shoppingX+3;
        mapWriting(L"milk",marginHand,marginInk,float(px(milkX)),float(px(24)),true,phase(0,8));
        const float milkEnd=milkX+mapTextWidth(L"milk",marginHand)*432.f/scaleWidth;
        // The lowercase m has a 15-pixel x-height in the retail handwriting.
        const float mid=24.f-7.5f*nibScale(marginHand)*432.f/scaleWidth;
        mapMark(2,milkX-2.f,milkEnd+2.f,mid,.45f,marginInk,phase(9,15));
        mapWriting(L"More shells!",marginHand,marginInk,float(px(shoppingX)),float(px(38)),true,phase(14,29));
        mapMark(0,shoppingX,shoppingX+shoppingWidth+1.f,40.8f,.42f,marginInk,phase(29,34));
        SetViewportOrgEx(dc,origin.x,origin.y,nullptr);
    }
    void paperMap() {
        const COLORREF mapInk=RGB(42,41,37);
        const int extra=MulDiv(w-scaleWidth,432,scaleWidth);
        const int mapWidth=386+extra, rightMargin=402+extra;
        auto note=[&](const wchar_t *text,int x,int centerY,HFONT f,COLORREF color) {
            mapLabel(text,px(x),px(centerY),f,color);
        };
        const int margin=(w-scaleWidth)/2;
        rect(0,0,432+extra,349,RGB(179,176,151));
        if (!draw_debug_art(DebugArt::notebook,dc,margin,0,scaleWidth,h))
            draw_debug_art(DebugArt::paper,dc,margin,0,scaleWidth,h);
        if (w>scaleWidth) {
            // Continue the paper and binding into the margins at the same
            // scale as the original sheet. The map and its ink are drawn next.
            GdiFlush();
            for (int y=0;y<h;++y) {
                auto *line=bits+size_t(y)*w;
                for (int x=0;x<margin;++x) line[margin-1-x]=line[margin+x];
                const int edge=margin+scaleWidth;
                for (int x=edge;x<w;++x) line[x]=line[edge-1-(x-edge)];
            }
        }
        // Leave the spiral binding clear. The map draws both through GDI and
        // directly into the DIB, so give both paths the same writing origin.
        const int binding=px(30);
        POINT previousOrigin{};
        SetViewportOrgEx(dc,0,binding,&previousOrigin);
        uint32_t *sheet=bits+size_t(binding)*w;
        note(gameMap.title(),24,29,mapHeading,mapInk);
        const float underlineEnd=24.f+mapTextWidth(gameMap.title(),mapHeading)*432.f/scaleWidth;
        note(L"N",386+extra,26,mapHand,mapInk);
        // A ballpoint underline and a north arrow in the margin.
        HPEN pen=CreatePen(PS_SOLID,std::max(1,px(1)),mapInk);
        auto previousPen=SelectObject(dc,pen);
        auto move=[&](int x,int y){MoveToEx(dc,px(x),px(y),nullptr);};
        auto to=[&](int x,int y){LineTo(dc,px(x),px(y));};
        mapMark(1,24,underlineEnd,45.f,.46f,mapInk);
        move(391+extra,52);to(392+extra,35);to(388+extra,42);move(392+extra,35);to(396+extra,42);
        mapMark(4,28,float(rightMargin),266.f,.35f,RGB(74,69,59));
        SelectObject(dc,previousPen);DeleteObject(pen);
        GdiFlush();
        auto landmarks=[&] {
            // Start at the measured end of the name and turn the nib back
            // at the actual entrance. Gameplay symbols are inked over it.
            HPEN pointer=CreatePen(PS_SOLID,std::max(2,int(std::lround(scaleWidth*1.16f/432.f))),RGB(61,58,51));
            const auto old=SelectObject(dc,pointer);
            for (const auto &pin:gameMap.annotations(mapWidth,208)) {
                float x=23+pin.x, y=53+pin.y;
                int labelX=pin.right ? 337+extra : 23;
                int labelY=std::max(60,std::min(250,int(std::lround(y))+(pin.right ? -10 : 8)));
                note(pin.label,labelX,labelY,mapHand,mapInk);
                float start=pin.right ? labelX-4.f : labelX+mapTextWidth(pin.label,mapHand)*432.f/scaleWidth+4.f;
                float elbow=start+(x-start)*.23f, elbowY=labelY+(pin.right ? .7f : 2.f);
                penSweep(start,labelY+1.f,elbow,elbowY,pin.right ? .8f : -1.f);
                penSweep(elbow,elbowY,x,y,pin.right ? -1.2f : 1.6f);
                float dx=x-elbow,dy=y-elbowY,len=std::max(1.f,std::hypot(dx,dy));
                dx/=len;dy/=len;
                const float head=std::min(5.4f,len*.34f);
                penSweep(x-head*dx-head*.51f*dy,y-head*dy+head*.51f*dx,x,y,.45f);
                penSweep(x,y,x-head*.80f*dx+head*.48f*dy,y-head*.80f*dy-head*.48f*dx,-.35f);
            }
            SelectObject(dc,old);DeleteObject(pointer);GdiFlush();
        };
        if (gameMap.ready()) gameMap.draw(sheet,w,px(23),px(53),px(mapWidth),px(208),false,landmarks);
        else note(L"Waiting for a player position",98+extra/2,148,mapHand,mapInk);
        // Space the printed groups by their actual mapInk widths at this resolution.
        // The half-widths are the visible silhouettes in the 32-unit symbol art.
        struct Key {MapSymbol kind;const wchar_t *label;int halfWidth;};
        constexpr Key key[]={{MapSymbol::ammo,L"Ammo",11},{MapSymbol::token,L"Save token",9},
                             {MapSymbol::door,L"Cuttable door",16}};
        const int radius=std::max(6,px(10)), iconGap=px(7);
        const int left=px(25), right=px(rightMargin), centerY=px(280);
        SelectObject(dc,mapHand);
        SetTextColor(dc,mapInk);
        std::array<int,std::size(key)> labelWidths{},halfWidths{};
        int used=0;
        for (size_t i=0;i<std::size(key);++i) {
            labelWidths[i]=mapTextWidth(key[i].label,mapHand);
            halfWidths[i]=MulDiv(radius,key[i].halfWidth,16);
            used+=2*halfWidths[i]+iconGap+labelWidths[i];
        }
        const int freeSpace=std::max(0,right-left-used);
        int offset=0;
        for (size_t i=0;i<std::size(key);++i) {
            const int groupX=left+offset+MulDiv(freeSpace,int(i),int(std::size(key)-1));
            drawMapSymbol(sheet,w,groupX+halfWidths[i],centerY,radius,key[i].kind);
            const int labelX=groupX+2*halfWidths[i]+iconGap;
            mapLabel(key[i].label,labelX,centerY,mapHand,mapInk);
            offset+=2*halfWidths[i]+iconGap+labelWidths[i];
        }
        // Both control schemes share one caption and baseline on the last ruled line.
        constexpr int footerY=301;
        const int caption=mapTextWidth(L"Back",mapHand);
        const int promptRight=rightMargin-MulDiv(caption,432,scaleWidth)-5;
        if (controllerHints) art(DebugArt::cancel,promptRight-16,footerY-8,16,16);
        else keycap(L"Esc",promptRight-25,footerY,25);
        mapLabel(L"Back",px(rightMargin)-caption,px(footerY),mapHand,mapInk);
        ink(L"▲",25,footerY-9,43,footerY+9,handwriting,RGB(98,35,37));
        note(L"I'm here",45,footerY,mapHand,RGB(98,35,37));
        mapScribbles(extra);
        prepareShopping(extra);
        SetViewportOrgEx(dc,previousOrigin.x,previousOrigin.y,nullptr);
    }
    void ink(const wchar_t *text,int x,int y,int right,int bottom,HFONT face,
             COLORREF color,UINT align=DT_LEFT) {
        RECT area{px(x),px(y),px(right),px(bottom)};
        SelectObject(dc,face); SetTextColor(dc,color);
        UINT flags=DT_NOPREFIX|align;
        if (!(align & DT_WORDBREAK)) {
            SIZE size{};
            GetTextExtentPoint32W(dc,text,int(wcslen(text)),&size);
            if (size.cx>area.right-area.left && face==normal) SelectObject(dc,small);
            flags|=DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS;
        }
        DrawTextW(dc,text,-1,&area,flags);
    }
    void rule(int x,int y,int right,COLORREF color) {
        POINT points[]={{px(x),px(y+1)},{px((x+right)/2),px(y-1)},{px(right),px(y)}};
        auto pen=CreatePen(PS_SOLID,std::max(1,px(1)),color);
        auto old=SelectObject(dc,pen); Polyline(dc,points,3); SelectObject(dc,old); DeleteObject(pen);
    }
    void achievementFooter(COLORREF color) {
        constexpr int centerY=365, captionGap=6;
        const wchar_t *captions[]={L"Browse",L"Page",L"Back"};
        const std::array<int,3> icons=controllerHints ? std::array<int,3>{20,62,17} : std::array<int,3>{38,38,25};
        std::array<int,3> widths{};
        int used=0;
        SelectObject(dc,small);
        for (int i=0;i<3;++i) {
            SIZE size{};
            GetTextExtentPoint32W(dc,captions[i],static_cast<int>(wcslen(captions[i])),&size);
            widths[i]=icons[i]+captionGap+(size.cx*432+w-1)/w;
            used+=widths[i];
        }
        // Four equal gaps center the actual ink groups across the sheet at any resolution.
        int advance=0;
        for (int i=0;i<3;++i) {
            const int x=advance+MulDiv(432-used,i+1,4);
            if (controllerHints) {
                if (i==0) art(DebugArt::stick,x,centerY-10,20,20);
                else if (i==1) {
                    shoulder(XBOX_BUTTON_LTRIGGER,x,centerY);
                    shoulder(XBOX_BUTTON_RTRIGGER,x+33,centerY);
                } else art(DebugArt::cancel,x,centerY-8,17,17);
            } else if (i==2) keycap(L"Esc",x,centerY,25);
            else {
                keycap(i==0 ? L"↑" : L"←",x,centerY,18);
                keycap(i==0 ? L"↓" : L"→",x+20,centerY,18);
            }
            ink(captions[i],x+icons[i]+captionGap,centerY-14,x+widths[i]+1,centerY+14,small,color);
            advance+=widths[i];
        }
    }
    void achievementsPage() {
        constexpr COLORREF blackInk=RGB(32,30,23), redInk=RGB(94,25,25), ivory=RGB(251,241,211);
        rect(0,0,432,389,RGB(179,176,151));
        art(DebugArt::notebook,0,0,432,389);
        draw_debug_art(DebugArt::blood,dc,px(328),px(38),px(98),px(80),49);
        ink(L"Achievements",24,39,315,93,journalTitle,redInk);
        drawnAchievements=achievements::unlocked();
        const std::wstring tally=std::to_wstring(drawnAchievements.count())+L" / "+std::to_wstring(achievements::count);
        ink(tally.c_str(),314,45,402,75,normal,blackInk,DT_RIGHT);
        ink(L"earned",313,68,402,89,handwriting,blackInk,DT_RIGHT);
        std::array<unsigned,achievements::count> ids{};
        int count=0;
        for (unsigned id=0;id<achievements::count;++id)
            if (matchesFilter(drawnAchievements[id])) ids[count++]=id;
        row=std::max(0,std::min(row,count-1));

        // The selected tab is underlined in Ash's red pencil.
        constexpr int tabStart[]={26,86,166,262};
        for (int i=0;i<static_cast<int>(std::size(filterNames));++i) {
            const bool active=i==static_cast<int>(achievementFilter);
            ink(filterNames[i],tabStart[i],91,tabStart[i+1],115,small,active ? redInk : blackInk,DT_CENTER);
            if (active) rule(tabStart[i]+8,115,tabStart[i+1]-8,redInk);
        }
        if (controllerHints) {
            shoulder(XBOX_BUTTON_BLACK,282,104); shoulder(XBOX_BUTTON_WHITE,315,104);
        } else keycap(L"Tab",321,104,24);
        ink(L"Filter",350,91,402,117,small,blackInk);
        rule(26,119,405,redInk);
        const int first=std::max(0,std::min(row-2,count-5));
        for (int pos=first;pos<std::min(count,first+5);++pos) {
            const unsigned i=ids[pos];
            const int y=126+30*(pos-first);
            const bool selected=pos==row;
            if (selected) {
                POINT strip[]={{px(19),px(y+3)},{px(195),px(y+1)},{px(411),px(y+2)},
                    {px(408),px(y+14)},{px(410),px(y+26)},{px(218),px(y+27)},{px(18),px(y+26)}};
                const auto oldPen=SelectObject(dc,GetStockObject(NULL_PEN));
                const auto oldBrush=SelectObject(dc,GetStockObject(DC_BRUSH));
                SetDCBrushColor(dc,RGB(87,30,27)); Polygon(dc,strip,7);
                SelectObject(dc,oldBrush); SelectObject(dc,oldPen);
            }
            art(drawnAchievements[i]?DebugArt::fullDrop:DebugArt::emptyDrop,24,y+2,25,25);
            ink(achievements::entry(i).title.c_str(),55,y,333,y+28,normal,selected?ivory:blackInk);
            ink(drawnAchievements[i]?L"Unlocked":L"Locked",335,y,401,y+28,small,selected?ivory:redInk,DT_RIGHT);
        }
        rule(26,282,405,redInk);
        if (count) {
            const unsigned id=ids[row];
            const auto &entry=achievements::entry(id);
            const wchar_t *section=entry.hidden ? L"Hidden" : id<9 ? L"Campaign" : id<12 ? L"Boss challenges" : id<16 ? L"Collections" : L"Arcade";
            ink(section,29,280,403,301,handwriting,redInk);
            ink(entry.description.c_str(),30,301,403,338,journalBody,blackInk,DT_WORDBREAK);
        } else {
            ink(achievementFilter==AchievementFilter::unlocked ? L"No achievements unlocked yet." : L"Every achievement is unlocked.",
                28,170,404,218,normal,blackInk,DT_CENTER);
        }
        rule(26,341,405,RGB(89,83,65));
        achievementFooter(blackInk);
    }
    void unlockBanner(int id) {
        // Crop a slip from the lined part of the same notebook at its natural proportions.
        rect(0,0,432,86,RGB(178,175,148));
        art(DebugArt::notebook,0,-111,432,405);
        draw_debug_art(DebugArt::blood,dc,px(350),px(-13),px(90),px(78),66);
        art(DebugArt::boomstick,10,7,72,72);
        const bool costume = id >= achievements::firstCostumeNotice;
        ink(costume ? L"Costume unlocked" : L"Achievement unlocked",94,5,403,39,mapTitle,RGB(94,25,25));
        rule(94,41,412,RGB(108,68,48));
        const wchar_t *name = costume ? outfits[id - achievements::firstCostumeNotice]
                                      : achievements::entry(id).title.c_str();
        ink(name,95,43,414,78,normal,RGB(28,25,19));
        GdiFlush(); current=true;
    }
    void drawNotebook() {
        if (page==Page::achievements) achievementsPage();
        else paperMap();
        GdiFlush(); version=revision; current=true;
    }
    void drawCostumePage(const CostumeView &view, double fogSeconds) {
        const auto &wardrobe=view.progress;
        const int row=view.selected;
        constexpr COLORREF white = RGB(241,235,213), dim = RGB(213,208,181), amber = RGB(255,204,109);
        rect(0,0,432,389,RGB(24,24,17)); rect(2,2,430,387,RGB(113,105,79));
        rect(4,4,428,385,RGB(37,35,25)); rect(6,6,426,383,RGB(6,22,10));
        drawFog(fogSeconds);
        art(DebugArt::logo,170,5,92,46);
        label(L"Costumes",18,46,414,36,title,white,DT_CENTER);
        rect(30,82,402,83,RGB(114,96,57));
        const bool canEquip = row <= view.lastModel && wardrobe.available.test(row);
        constexpr int visible=7;
        const int first=std::max(0,std::min(row-visible+2,int(std::size(outfits))-visible));
        for (int i=first; i<first+visible; ++i) {
            const int y=85+32*(i-first), rh=32;
            if (i == row) {
                // Feather the warm focus light into the same fog as the frontend.
                GdiFlush();
                int x0=px(20), x1=px(216), y0=px(y), y1=px(y+rh);
                for (int v=y0; v<y1; ++v) for (int u=x0; u<x1; ++u) {
                    float dx=(2.f*(u-x0)/(x1-x0)-1.f), dy=(2.f*(v-y0)/(y1-y0)-1.f);
                    float glow=(1.f-dx*dx)*(1.f-dy*dy);
                    uint32_t c=bits[v*w+u];
                    bits[v*w+u]=(std::min(255u,((c>>16)&255)+unsigned(70*glow))<<16) |
                        (std::min(255u,((c>>8)&255)+unsigned(40*glow))<<8) | (c&255);
                }
                if (!art(DebugArt::cursor,21,y+(rh-13)/2,11,13)) label(L"›",20,y,34,rh,normal,amber);
            }
            const wchar_t *value = i>view.lastModel ? L"Unavailable" : !wardrobe.available.test(i) ? L"Locked" :
                                   i==int(view.equipped) ? L"Equipped" : L"";
            label(outfits[i],39,y,217,22,normal,i==row ? amber : white);
            label(value,40,y+18,188,14,small,i==row ? amber : dim);
        }
        rect(30,313,402,314,RGB(114,96,57));
        label((std::to_wstring(row+1)+L" / "+std::to_wstring(std::size(outfits))).c_str(),336,54,399,17,small,dim,DT_RIGHT);
        const std::wstring description = row > view.lastModel ? L"Requires the wardrobe model." :
            canEquip ? outfitDescriptions[row] : costumeRequirement(static_cast<AshCostume>(row), wardrobe);
        label(description.c_str(),16,317,416,34,small,dim,DT_CENTER|DT_WORDBREAK);
        if (view.gamepad) {
            art(DebugArt::stick,81,354,19,19);
            label(L"Stick  Move",103,352,189,23,small,white);
            if (canEquip) {
                if (!art(DebugArt::accept,237,355,17,17)) label(L"A",237,352,256,23,small,white);
                label(L"Equip",259,352,322,23,small,white);
            }
            if (!art(DebugArt::cancel,329,355,17,17)) label(L"B",329,352,348,23,small,white);
            label(L"Back",351,352,415,23,small,white);
        } else {
            keycap(L"\u2191",68,364,17);
            keycap(L"\u2193",87,364,17);
            label(L"Move",110,352,184,23,small,white);
            if (canEquip) {
                keycap(L"Enter",217,364,36);
                label(L"Equip",259,352,322,23,small,white);
            }
            keycap(L"Esc",319,364,26);
            label(L"Back",351,352,415,23,small,white);
        }
        GdiFlush();
    }
    void drawCostumes(const CostumeView &view, uint64_t now,PreviewBackdrop backdrop) {
        const int x=px(191), y=px(84), width=px(226), height=px(228);
        const uint64_t fog=now/33333333ull;
        const bool changed=!current || version!=view.revision;
        if (changed || fogFrame!=fog) {
            drawCostumePage(view,double(now)*1.e-9);
            previewBackdrop.resize(size_t(width)*height);
            for (int v=0;v<height;++v)
                std::copy_n(bits+(y+v)*w+x,width,previewBackdrop.data()+v*width);
            current=true; version=view.revision; fogFrame=fog;
        } else {
            for (int v=0;v<height;++v)
                std::copy_n(previewBackdrop.data()+v*width,width,bits+(y+v)*w+x);
        }
        const double seconds=now>=view.started ? double(now-view.started)*1.e-9 : 0.;
        const auto model=static_cast<AshCostume>(view.selected);
        const bool locked=!view.progress.available.test(view.selected);
        if (!backdrop.pixels) backdrop={previewBackdrop.data(),width,width,height};
        if (!draw_costume_preview(bits,w,x,y,width,height,model,seconds,locked,backdrop)) {
            label(L"Preview unavailable",194,190,400,30,small,RGB(213,208,181),DT_CENTER);
            GdiFlush();
        }
    }
};
#include "necronomicon.inc"
#include "cheat_menu.inc"
survival::PageInput pageInput;
survival::Counters survivalStatus;

// Cache the small cutouts at the HUD scale. Only their opacity changes
// while playing, so the final second never invalidates the text or the art.
void paintScrollEffects(uint32_t *pixels,unsigned width,unsigned height,int left,int top,
                        int size,const survival::Counters &s) {
    const unsigned opacity[]={s.speedAlpha,s.ammoAlpha,s.strengthAlpha};
    constexpr int icons=int(std::size(opacity));
    const int atlasWidth=icons*size;
    if ((!s.speedAlpha && !s.ammoAlpha && !s.strengthAlpha) || size<1 || left<0 || top<0 ||
        left+atlasWidth>int(width) || top+size>int(height)) return;
    static Panel art;
    static std::vector<uint32_t> cutouts;
    constexpr int samples=3;
    if (!art.resize(atlasWidth*samples,36,12*size*samples)) return;
    if (!art.current) {
        constexpr uint32_t key=0xff00ff;
        std::fill_n(art.bits,art.w*art.h,key);
        int origin=0;
        auto path=[&](COLORREF color,int stroke,std::initializer_list<POINT> points) {
            POINT p[32];
            int n=0;
            for (auto xy:points) p[n++]={origin+art.px(xy.x),art.px(xy.y)};
            auto pen=CreatePen(PS_SOLID,std::max(1,art.px(stroke)),color);
            auto brush=CreateSolidBrush(color);
            auto oldPen=SelectObject(art.dc,pen);
            auto oldBrush=SelectObject(art.dc,brush);
            if (stroke) Polyline(art.dc,p,n);
            else Polygon(art.dc,p,n);
            SelectObject(art.dc,oldBrush);
            SelectObject(art.dc,oldPen);
            DeleteObject(brush);
            DeleteObject(pen);
        };
        const auto ink=RGB(32,16,9),gold=RGB(219,153,66),bone=RGB(255,238,174);
        // A winged boot, facing right.
        path(ink,0,{{2,4},{19,8},{25,8},{23,20},{32,23},{34,28},{31,31},{11,31},
                    {12,23},{6,20},{10,19},{4,14},{8,14},{3,10}});
        path(gold,0,{{17,10},{23,10},{21,21},{30,24},{32,27},{29,29},{13,29},{15,21}});
        path(bone,0,{{4,6},{18,10},{19,14},{9,11}});
        path(bone,0,{{7,12},{19,15},{18,18},{12,16}});
        path(bone,0,{{10,18},{18,19},{17,22}});
        path(ink,1,{{13,26},{18,25},{23,27},{31,26}});
        path(bone,2,{{22,22},{29,24}});
        // Brass-capped red shells with an ivory infinity mark.
        origin=size*samples;
        for (int i=0;i<2;++i) {
            path(ink,0,{{6,6},{15,4},{18,22},{7,24}});
            path(RGB(185,50,29),0,{{8,7},{14,6},{16,20},{10,21}});
            path(RGB(255,140,83),1,{{10,8},{11,18}});
            path(gold,0,{{7,6},{15,4},{15,9},{8,10}});
            path(bone,1,{{8,6},{14,5}});
            origin+=size*samples/3;
        }
        origin=size*samples;
        const std::initializer_list<POINT> loop={{18,24},{13,19},{9,19},{6,21},{5,24},{6,27},
            {9,29},{13,29},{23,19},{27,19},{30,21},{31,24},{30,27},{27,29},{23,29},{18,24}};
        path(ink,7,loop);
        path(bone,3,loop);
        // Extra Strength. Raised fist, curled thumb and a red wrist wrap.
        origin=2*size*samples;
        path(ink,0,{{4,10},{6,6},{10,6},{12,3},{17,3},{19,4},{24,4},{26,7},{30,7},
                    {32,10},{32,20},{27,26},{27,33},{10,33},{10,26},{4,19}});
        const auto knuckle=[&](int x,int y,int h) {
            path(gold,0,{{x,y+1},{x+1,y},{x+4,y},{x+4,h-1},{x+3,h},{x,h-1}});
            path(bone,0,{{x,y+1},{x+1,y},{x+4,y},{x+4,y+2},{x+1,y+3},{x+1,h-2},{x,h-2}});
        };
        knuckle(6,8,15);
        knuckle(12,5,14);
        knuckle(18,6,14);
        knuckle(24,9,16);
        path(gold,0,{{6,16},{10,17},{13,16},{17,16},{13,20},{12,24},{7,19}});
        path(gold,0,{{13,25},{17,21},{23,20},{20,18},{15,19},{19,15},{24,16},
                     {28,13},{30,13},{30,19},{25,25}});
        path(bone,2,{{16,18},{20,16},{24,17},{29,13}});
        path(RGB(185,50,29),0,{{12,27},{25,27},{25,31},{12,31}});
        path(bone,1,{{12,28},{25,27}});
        path(gold,1,{{12,31},{25,30}});
        GdiFlush();
        cutouts.resize(atlasWidth*size);
        for (int y=0;y<size;++y) for (int x=0;x<atlasWidth;++x) {
            unsigned r=0,g=0,b=0,a=0;
            for (int j=0;j<samples;++j) for (int i=0;i<samples;++i) {
                const auto c=art.bits[(y*samples+j)*art.w+x*samples+i]&0xffffff;
                if (c==key) continue;
                r+=c>>16; g+=(c>>8)&255; b+=c&255; a+=255;
            }
            constexpr int area=samples*samples;
            cutouts[y*atlasWidth+x]=(a/area<<24)|(r/area<<16)|(g/area<<8)|(b/area);
        }
        art.current=true;
    }
    for (int i=0;i<icons;++i) {
        const unsigned strength=opacity[i];
        if (!strength) continue;
        // Stable slots as effects expire. Arcade has no free-ammo pickup.
        const int slot=(!s.wave && i==2) ? 1 : i;
        for (int y=0;y<size;++y) {
            const auto src=cutouts.data()+y*atlasWidth+i*size;
            auto dst=pixels+(top+y)*width+left+slot*size;
            for (int x=0;x<size;++x) {
                const unsigned alpha=((src[x]>>24)*strength+128)>>8;
                if (alpha) dst[x]=(dst[x]&0xff000000u) |
                    (leaves::shade(dst[x],256-alpha)+leaves::shade(src[x],strength));
            }
        }
    }
}

// A small strip below the carved health meter. Read the simulation only
// on the game thread. Rebuild the glyph mask once per tick of the clock,
// on a kill or wave change, or when the player resizes the window.
void paintSurvival(uint32_t *pixels,unsigned width,unsigned height) {
    static Panel strip;
    static survival::Counters cached;
    const auto s=survivalStatus;
    const int ref=MulDiv(432,std::min(height,width*3/4),720);
    const int w=MulDiv(232,ref,432);
    if (!s.wave || w<96 || !strip.resize(w,50,ref)) return;
    auto px=[](int x){return strip.px(x);};
    const int left=int(width)/10-px(8), top=MulDiv(height,179,1000);
    if (left<0 || top<0 || left+w>int(width) || top+strip.h>int(height)) return;
    if (!strip.current || s.wave!=cached.wave || s.kills!=cached.kills || s.seconds!=cached.seconds) {
        const uint8_t *font=guest<uint8_t>(0x162952c);
        std::fill_n(strip.bits,w*strip.h,0u);
        auto label=[&](int x,int end,int align,int baseline,float size,const char *text) {
            float scale=size*ref/432.f;
            int span=draw_frontend_caption(nullptr,font,text,0,0,scale);
            const int room=px(end)-px(x);
            if (span>room) {
                scale*=float(room)/span;
                span=draw_frontend_caption(nullptr,font,text,0,0,scale);
            }
            draw_frontend_caption(strip.dc,font,text,px(x)+(room-span)*align/2,px(baseline),scale);
        };
        char buf[48];
        snprintf(buf,sizeof buf,"Wave %u",s.wave);
        label(8,82,0,21,.70f,buf);
        snprintf(buf,sizeof buf,"%u %s",s.kills,s.kills==1 ? "kill" : "kills");
        label(86,160,1,21,.66f,buf);
        snprintf(buf,sizeof buf,"%u:%02u",s.seconds/60,s.seconds%60);
        label(164,224,2,21,.70f,buf);
        const unsigned tier=survival::tier(s.seconds,survival::timeGoals);
        static constexpr const char *goals[]={"Bronze","Silver","Gold"};
        static constexpr uint32_t metal[]={0xf1b57c,0xdce4eb,0xffda74};
        const uint32_t accent=metal[std::min(2u,tier)];
        if (tier<3) snprintf(buf,sizeof buf,"%s %u:00",goals[tier],survival::timeGoals[tier]/60);
        else snprintf(buf,sizeof buf,"Gold earned");
        label(8,102,0,40,.55f,buf);
        GdiFlush();
        // The lower rule fills from the previous medal to the next.
        const unsigned start=tier ? survival::timeGoals[tier-1] : 0;
        const int a=px(109), b=px(221), y0=px(36);
        const int tip=tier==3 ? b : a+MulDiv(b-a,s.seconds-start,survival::timeGoals[tier]-start);
        const int radius=std::max(1,px(3)), line=std::max(1,px(2));
        const int row=px(26), wave=px(84), edge=px(9), offset=std::max(1,px(1));
        // Work backwards so the upper-left sample still contains the original
        // mask. A short shadow keeps light ink legible against street lamps.
        for (int y=strip.h-1;y>=0;--y) {
            const int dy=std::abs(y-y0);
            for (int x=w-1;x>=0;--x) {
                auto &p=strip.bits[y*w+x];
                unsigned ink=p>>24;
                uint32_t tint=y>row ? accent : x<wave ? 0xffda88 : 0xfff2d3;
                unsigned shadow=(x>=offset && y>=offset) ? strip.bits[(y-offset)*w+x-offset]>>24 : 0;
                if (y>row && x>=a-radius) {
                    if (dy+std::abs(x-tip)<=radius) { ink=255; tint=0xffebbd; }
                    else if (x>=a && x<b && dy*2<line) ink=x<tip ? 235 : 83;
                }
                const int feather=std::min({x,w-1-x,y,strip.h-1-y,edge});
                const unsigned dark=std::max(shadow*3/4,unsigned(110*feather/edge));
                const unsigned opacity=ink+((255-ink)*dark>>8);
                p=(opacity<<24) | leaves::shade(tint,ink);
            }
        }
        strip.current=true;
        cached=s;
    }
    for (int y=0;y<strip.h;++y) {
        auto dst=pixels+(top+y)*width+left;
        const auto src=strip.bits+y*w;
        for (int x=0;x<w;++x)
            dst[x]=(dst[x]&0xff000000u) | (leaves::shade(dst[x],256-(src[x]>>24))+(src[x]&0xffffff));
    }
    const int icon=px(36);
    paintScrollEffects(pixels,width,height,left+w+px(2),top+(strip.h-icon)/2,icon,s);
}

void paintWardrobePrompt(uint32_t *pixels, unsigned width, unsigned height) {
    static Panel prompt;
    static int lastBinding=-1,lastStyle=-1;
    static bool lastEnhanced=false;
    static std::vector<uint32_t> caption;
    constexpr const wchar_t *keys[]={L"A",L"B",L"X",L"Y",L"LB",L"RB",L"LT",L"RT",
        L"\u2191",L"\u2193",L"\u2190",L"\u2192",L"Start",L"Back",L"LS",L"RS",L"V"};
    constexpr DebugArt faces[]={DebugArt::accept,DebugArt::cancel,DebugArt::faceX,DebugArt::faceY};
    const int binding=controllerHints ? int(sourceButton(XBOX_BUTTON_Y)) : CONTROLLER_BUTTONS;
    const int ref=MulDiv(432,height,720);
    const bool enhanced=enhancedArt.load();
    if (lastBinding!=binding || lastStyle!=promptStyle.load() || prompt.scaleWidth!=ref || lastEnhanced!=enhanced || caption.empty()) {
        const uint8_t *font=guest<uint8_t>(0x162952c);
        const float scale=.94f*ref/432.f;
        const int lead=draw_frontend_caption(nullptr,font,"Press",0,0,scale);
        const int tail=draw_frontend_caption(nullptr,font,"to open wardrobe",0,0,scale);
        const int cap=binding<4 ? 22 : binding<8 ? 29 : binding==12 || binding==13 ? (playStation()?48:31) : 20;
        const int gap=MulDiv(5,ref,432), margin=MulDiv(4,ref,432);
        const int iconX=margin+lead+gap, tailX=iconX+MulDiv(cap,ref,432)+gap;
        const int w=tailX+tail+margin;
        if (!lead || !tail || w>int(width) || !prompt.resize(w,36,ref)) return;
        prompt.capture(caption,[&] {
            draw_frontend_caption(prompt.dc,font,"Press",margin,prompt.px(26),scale);
            const int u=MulDiv(iconX,432,ref);
            if (binding<4) prompt.art(faces[binding],u,6,cap,cap);
            else if (binding<8) prompt.shoulder(binding,u,17);
            else prompt.keycap(binding>=12 && binding<16 ? auxButton(binding) : keys[binding],u,17,cap);
            draw_frontend_caption(prompt.dc,font,"to open wardrobe",tailX,prompt.px(26),scale);
        });
        lastBinding=binding; lastEnhanced=enhanced; lastStyle=promptStyle.load();
    }
    const int left=(int(width)-prompt.w)/2, top=int(height)*86/100-prompt.h/2;
    prompt.composite(pixels,width,height,left,top,caption,256);
}

void paintSkipPrompt(uint32_t *pixels,unsigned width,unsigned height,const StoryHudNotice &notice) {
    // Keep the two targets stationary. Only the held button fills clockwise,
    // starting at twelve o'clock, even between game simulation ticks.
    static Panel hint;
    static bool pad,ps,enhanced;
    static int acceptX,startX;
    struct ArcPixel { int dx,dy; unsigned coverage; float phase; };
    static std::vector<ArcPixel> ring;
    static std::vector<uint32_t> caption;
    const int ref=MulDiv(432,height,720);
    if (ref<120) return;
    const bool newLayout=hint.scaleWidth!=ref || pad!=controllerHints || ps!=playStation() ||
                         enhanced!=enhancedArt.load() || caption.empty();
    if (newLayout) {
        const uint8_t *font=guest<uint8_t>(0x162952c);
        const float scale=.86f*ref/432.f;
        auto px=[ref](int v) { return MulDiv(v,ref,432); };
        auto span=[&](const char *s) { return draw_frontend_caption(nullptr,font,s,0,0,scale); };
        const int lead=span("Hold"), join=span("or"), tail=span("to skip");
        const int half=controllerHints ? 24 : 28;
        const int first=4+MulDiv(lead,432,ref)+half;
        const int second=first+half*2+MulDiv(join,432,ref);
        const int w=px(second+half+5)+tail;
        if (!lead || !join || !tail || w>int(width) || !hint.resize(w,56,ref)) return;
        pad=controllerHints; ps=playStation(); enhanced=enhancedArt.load();
        acceptX=px(first); startX=px(second);
        hint.capture(caption,[&] {
            auto text=[&](const char *s,int x) {
                draw_frontend_caption(hint.dc,font,s,px(x),px(34),scale,0xffedbf);
            };
            text("Hold",4);
            text("or",first+half);
            text("to skip",second+half);
            if (pad) {
                hint.art(DebugArt::accept,first-13,15,26,26);
                hint.padSymbol(second-14,14,28,true);
            } else {
                hint.keycap(L"Z",first-11,28,22,22);
                hint.keycap(L"Enter",second-18,28,36,20);
            }
        });
        ring.clear();
        const float radius=(pad ? 17.5f : 22.0f)*ref/432.f;
        const float stroke=std::max(.9f,1.45f*ref/432.f);
        const int extent=int(std::ceil(radius+stroke+.5f));
        for (int dy=-extent;dy<=extent;++dy) for (int dx=-extent;dx<=extent;++dx) {
            float x=dx+.5f,y=dy+.5f;
            float coverage=stroke+.5f-std::abs(std::sqrt(x*x+y*y)-radius);
            if (coverage<=0) continue;
            float phase=std::atan2(x,-y)*(256.f/6.2831853f);
            ring.push_back({dx,dy,unsigned(256*std::min(1.f,coverage)),phase<0 ? phase+256 : phase});
        }
    }
    const int right=std::max(3,hint.px(24)),top=hint.px(10),left=int(width)-right-hint.w;
    if (left<0 || top+hint.h+hint.px(2)>int(height)) return;
    hint.composite(pixels,width,height,left,top,caption,notice.opacity);
    for (unsigned key : {STORY_INPUT_CONSUME_ACCEPT,STORY_INPUT_CONSUME_START}) {
        const int cx=left+(key==STORY_INPUT_CONSUME_ACCEPT ? acceptX : startX);
        const int cy=top+hint.px(28);
        const bool active=key==notice.button;
        for (const auto &p:ring) {
            auto &dst=pixels[size_t(cy+p.dy)*width+cx+p.dx];
            const int strength=!active || notice.progress==0 ? 0 : notice.progress==256 ? 256 :
                std::max(0,std::min(256,int((notice.progress-p.phase)*112+128)));
            const unsigned a=p.coverage*notice.opacity/256;
            const auto color=leaves::shade(0x72654b,256-strength)+leaves::shade(0xffda77,strength);
            dst=(dst&0xff000000u)|(leaves::shade(dst,256-a)+leaves::shade(color,a));
        }
    }
}
void paintStoryNotice(uint32_t *pixels,unsigned width,unsigned height,const StoryHudNotice &notice) {
    static Panel hint;
    static const wchar_t *lastText=nullptr;
    const int ref=std::max(1,MulDiv(432,height,720)), widthPx=MulDiv(158,ref,432);
    const int margin=std::max(2,int(height)/40);
    const bool redraw=hint.scaleWidth!=ref || lastText!=notice.text;
    if (widthPx<=0 || !hint.resize(widthPx,25,ref) ||
        int(width)<widthPx+margin || int(height)<hint.h+margin) return;
    if (redraw) {
        hint.rect(0,0,158,25,RGB(12,14,12));
        hint.ink(notice.text,3,0,155,24,hint.small,RGB(231,222,194),DT_CENTER);
        lastText=notice.text;
        GdiFlush();
    }
    for (int y=0;y<hint.h;++y)
        memcpy(pixels+size_t(margin+y)*width+width-widthPx-margin,hint.bits+y*widthPx,widthPx*sizeof(*pixels));
}
void closeMuseumExhibit() {
    if (!museumExhibit) return;
    const auto *entry=museum_exhibit(museumExhibit);
    if (entry && entry->recollection)
        game_audio_museum_recollection(0,0.f);
    museumExhibit=0;
}
struct InspectionOrbit {
    float yaw{},pitch{.09f},yawRate{},pitchRate{};
    float scroll{},scrollMax{};
    bool needsLayout{true};
    uint64_t last{};
    POINT mouse{};
    bool dragging{};
    void update(float x,float y,float read) {
        const uint64_t now=xbox_HostNowNs();
        const float dt=last ? std::min(.07f,float(now-last)*1.e-9f) : 0.f;
        last=now;
        const float amount=std::max(0.f,(std::abs(read)-.22f)/.78f);
        scroll=std::max(0.f,std::min(scrollMax,scroll+std::copysign(amount,read)*65.f*dt));
        float len=std::hypot(x,y);
        float speed=std::pow(std::max(0.f,std::min(1.f,(len-.16f)/.84f)),1.6f);
        float wantedX=len>0 ? 1.65f*x/len*speed : 0;
        float wantedY=len>0 ? 1.18f*y/len*speed : 0;
        POINT point{};
        const bool down=xbox_FramebufferKeyDown(VK_LBUTTON) && GetCursorPos(&point);
        if (down && dragging && dt>.001f) {
            wantedX=std::max(-4.f,std::min(4.f,.006f*float(point.x-mouse.x)/dt));
            wantedY=std::max(-3.f,std::min(3.f,.006f*float(mouse.y-point.y)/dt));
        }
        mouse=point;dragging=down;
        const float decay=std::exp(-10.f*dt);
        // Integrate the exponential exactly, including the short coast on release.
        yaw=std::remainder(yaw+wantedX*dt+(yawRate-wantedX)*(1-decay)/10.f,6.2831853f);
        pitch=std::max(-1.22f,std::min(1.22f,pitch+wantedY*dt+(pitchRate-wantedY)*(1-decay)/10.f));
        yawRate=wantedX+(yawRate-wantedX)*decay;pitchRate=wantedY+(pitchRate-wantedY)*decay;
        if (std::abs(yawRate)<.001f && !wantedX) yawRate=0;
        if (std::abs(pitchRate)<.001f && !wantedY) pitchRate=0;
    }
} museumOrbit;
float museumYaw, museumPitch;
bool museumAtEntrance, museumGalleryStep;
museum_entry::Opening museumOpening;
unsigned museumSkipHeld=0;
Point museumPosition{};
std::atomic<float> crownLight{};
// The visitor stays in the lobby. Only the lens travels to the Wardrobe, so
// the shot never moves the player through a door, trigger or inspection zone.
struct CrownReveal {
    static constexpr float returnAt=5.65f, end=6.08f;
    float time=-1;
    bool armed=false;
    Point base{};
    bool active() const { return time>=0; }
    bool onDisplay() const { return active() && time<returnAt; }
    void tick(float seconds) {
        if (!museum_world_visible() || visible.load()) return;
        if (armed) {
            const auto *stand=museum_royal_exhibit();
            if (!stand) return;
            base={stand->x,stand->floor,stand->z};
            armed=false;
            time=0;
            game_audio_museum_reveal(effectsVolume(),musicVolume());
        } else if (active()) {
            if (time<returnAt && time+seconds>=returnAt) game_audio_stop_museum_reveal();
            time+=seconds;
            if (time>=end) {
                time=-1;
                achievements::finishCrownReveal();
            }
        }
    }
    void skip() {
        if (time<.4f || time>=returnAt) return;
        game_audio_stop_museum_reveal();
        time=returnAt;
        achievements::finishCrownReveal();
    }
    float light() const {
        if (!onDisplay()) return 0;
        // A pair of soft misfires, then the warm key light holds on the crown.
        return .01f+.46f*motionBeat(time,.33f,.55f,.76f)+.69f*motionBeat(time,.76f,.94f,1.15f)
            +smoothFraction((time-1.10f)/.52f);
    }
    void view(float *eye,float *target,float *back) const {
        const float pull=smoothFraction((time-.4f)/3.9f);
        const float lift=smoothFraction((time-.65f)/3.0f);
        const float orbit=smoothFraction(time/5.45f);
        const float x=base[0],y=base[1],z=base[2];
        eye[0]=x+33.f+28.f*pull;
        eye[1]=y+6.f+7.5f*lift;
        eye[2]=z-10.f+15.f*orbit;
        target[0]=x+6.f*(1.f-pull);
        target[1]=y+4.3f+10.7f*lift;
        target[2]=z;
        const float len=std::hypot(eye[0]-target[0],eye[2]-target[2]);
        back[0]=(eye[0]-target[0])/len;
        back[2]=(eye[2]-target[2])/len;
    }
    void matte(uint32_t *pixels,unsigned w,unsigned h) const {
        const float visibility=smoothFraction(time/.38f)*(1-motionBeat(time,returnAt-.39f,returnAt,end));
        const size_t bar=onDisplay() ? size_t(h/20)*w : 0;
        const size_t count=size_t(w)*h;
        std::fill_n(pixels,bar,0xff000000u);
        std::fill_n(pixels+count-bar,bar,0xff000000u);
        if (visibility>=1) return;
        const unsigned scale=unsigned(256*visibility);
        for (size_t i=bar;i<count-bar;++i) {
            const unsigned v=pixels[i];
            pixels[i]=(v&0xff000000u)|((((v&0xff00ff)*scale)>>8)&0xff00ff)|
                      ((((v&0xff00)*scale)>>8)&0xff00);
        }
    }
} crownReveal;

MuseumVisitor museumVisitor;
struct MuseumMotion {
    float axes[4]{};
    float strafeSpeed{}, forwardSpeed{}, yawRate{}, pitchRate{};
    float stepX{},stepZ{};

    void readSticks(const int16_t raw[4]) {
        recomp_shape_player_sticks(raw,axes);
        // At full deflection a small bias on the other axis escapes a radial
        // dead zone. Keep nearly level pans and strafes on their intended axis.
        for (int i : {0,2}) {
            const float x=axes[i],y=axes[i+1];
            const float a=std::max(0.f,std::abs(x)-.085f*std::abs(y));
            const float b=std::max(0.f,std::abs(y)-.085f*std::abs(x));
            if (a || b) {
                const float scale=std::hypot(x,y)/std::hypot(a,b);
                axes[i]=std::copysign(a*scale,x);axes[i+1]=std::copysign(b*scale,y);
            }
        }
        // Keep a loose right stick centred while the other thumb is walking.
        // During a strafe, suppress small resting stick biases and keep
        // horizontal pans level. Still allow a deliberate diagonal look.
        const float lateral=std::abs(axes[0]);
        const float dead=.045f+.06f*lateral;
        const float look=std::hypot(axes[2],axes[3]);
        const float gain=look>dead ? (look-dead)/((1.f-dead)*look) : 0.f;
        axes[2]*=gain;axes[3]*=gain;
        const float band=.08f*std::abs(axes[2])+.045f*lateral;
        axes[3]=std::copysign(std::max(0.f,std::abs(axes[3])-band)/(1.f-band),axes[3]);
    }
    // Return the distance traveled as velocity approaches its target. Integrating
    // the whole interval keeps the response consistent across frame rates.
    static float advance(float &velocity,float target,float dt,float response) {
        const float gain=-std::expm1(-dt/response);
        const float travel=target*dt+(velocity-target)*response*gain;
        velocity+=(target-velocity)*gain;
        if (target==0 && std::abs(velocity)<.001f) velocity=0;
        return travel;
    }
    void tick(float dt) {
        constexpr float walkSpeed=51.f;
        // Match the campaign camera settings. Raising the orbit camera looks
        // down, whereas positive first-person pitch raises the look target.
        float lookX=axes[2],lookY=axes[3];
        recomp_camera_look(&lookX,&lookY);
        const float yawTarget=2.32f*lookX;
        const float pitchTarget=-1.82f*lookY;
        // A released look stick leaves the player's aim exactly where it was.
        if (!yawTarget) yawRate=0;
        if (!pitchTarget) pitchRate=0;
        const float turn=advance(yawRate,yawTarget,dt,.065f);
        const float heading=museumYaw+.5f*turn;
        museumYaw=std::remainder(museumYaw+turn,6.2831853f);
        const float tilt=advance(pitchRate,pitchTarget,dt,.065f);
        // Stop just short of vertical so the look and up vectors stay independent.
        constexpr float down=-1.55f, up=1.22f;
        museumPitch=std::max(down,std::min(up,museumPitch+tilt));
        if ((museumPitch==up && pitchRate>0) || (museumPitch==down && pitchRate<0)) pitchRate=0;

        const float s=std::sin(heading),c=std::cos(heading);
        // Ease sideways in camera space. A reversal remains on the same horizontal line.
        const float strafe=advance(strafeSpeed,40.f*axes[0],dt,axes[0] ? .13f : .045f);
        const float forward=advance(forwardSpeed,walkSpeed*axes[1],dt,axes[1] ? .085f : .045f);
        stepX=s*forward-c*strafe;
        stepZ=-c*forward-s*strafe;
    }
} museumMotion;
// The velvet ropes span the full arch from X 1140 to 1212 at Z 983.
// Stop short of the brass bases, including the original signpost collision.
constexpr float staffStop=990.5f;
bool museumStaffLane(float x) { return std::abs(x-1176.f)<=36.f; }
bool museumWithinHub(const Point &p) {
    if (p[1]<46.f || p[1]>67.f || !museum_gallery_passable(p[0],p[2])) return false;
    // Only the two public galleries extend beyond the original lobby floor.
    if (museum_gallery_walking(p[0],p[2])) return true;
    return p[0]>=938.f && p[0]<=1414.f && p[2]<=1342.f &&
           p[2]>=(museumStaffLane(p[0]) ? staffStop : 960.f);
}
// EDMap3 groups 300 and 301 are mirrored across the lobby. Solve both
// 39-step flights in east coordinates, testing the exhibits in world space.
namespace museumStairs {
constexpr float centre=1176.f;
float mirror(float x,bool west) { return west ? 2*centre-x : x; }
constexpr float cx=1368.f, cz=1128.f, stretch=1.047f, clear=2.75f;
constexpr float inner=48.f+clear, outer=94.f-clear;
constexpr float approach=1330.f;
bool active(const Point &p) {
    const bool west=p[0]<centre;
    if (west ? !museum_has_npcs() : !museum_has_bestiary()) return false;
    const float x=mirror(p[0],west);
    return p[1]>81.f || (x>=approach && p[2]>=cz-outer && p[2]<=cz-inner) ||
           (x>=cx && p[1]>48.f && p[2]>=1034.f && p[2]<=1222.f);
}
bool step(Point &p,float x,float z) {
    const bool west=p[0]<centre;
    x=mirror(x,west);
    float y;
    if (x>=cx && z<1226.f) {
        const float dx=(x-cx)/stretch, dz=z-cz;
        const float r=std::hypot(dx,dz);
        // Project the complete step onto a curved rail. Reject only an
        // approach through the solid side wall, never the tangential motion.
        if (r<inner-1.1f || r>outer+1.1f) return false;
        const float scale=std::max(inner,std::min(outer,r))/r;
        x=cx+stretch*dx*scale;
        z=cz+dz*scale;
        y=48.f+39.f*std::atan2(dx,-dz)/3.14159265f;
    } else if (p[1]<67.f) {
        // The lobby continues past the inner end of the railing. Allow
        // stepping off the approach here and return to native collision.
        if (z<cz-outer || (x>cx-clear && z>cz-inner)) return false;
        y=48.f;
    } else {
        y=87.f;
        const bool landing=x>=1320.f+clear && x<=cx-clear &&
                           z>=1176.f+clear && z<=1320.f-clear;
        const bool stairTop=x>=cx-clear && x<=cx && z>=cz+inner && z<=cz+outer;
        const bool threshold=x>=cx-clear && x<=cx && std::abs(z-1272.f)<=16.32f-clear;
        if (!(landing || stairTop || threshold || (x>=cx && museum_gallery_walking(mirror(x,west),z,y)))) return false;
        // The bench occupies the middle of the far end of the balcony.
        if (z>1310.9f-clear && x>1333.6f-clear && x<1354.3f+clear) return false;
        if (!museum_gallery_passable(mirror(x,west),z,y)) return false;
    }
    p={mirror(x,west),y,z};
    return true;
}
}
bool museumReady() {
    return story_museum_active() && *guest<unsigned>(0x160f64)==3 &&
           playerHasControl(playerActor()) && !cinematicCameraActive();
}
void paintMuseum(uint32_t *pixels,unsigned width,unsigned height) {
    if (crownReveal.active()) {
        crownReveal.matte(pixels,width,height);
        return;
    }
    if (!museumExhibit) return;
    static Panel exhibit;
    const auto *info=museum_exhibit(museumExhibit);
    if (!info) return;
    const int reference=std::min<int>(width-8,MulDiv(770,height,720));
    constexpr int designHeight=357;
    if (reference<90 || !exhibit.resize(reference,designHeight,reference)) return;
    static int lastId{},lastWidth{};
    static float lastYaw{},lastPitch{};
    static bool lastController{},lastPS{};
    static int lastScroll{};
    static uint64_t lastArc{};
    const auto arc=info->title==L"Electric Sword" ? lightning::millis()/66 : 0;
    const bool modelChanged=lastId!=museumExhibit || lastWidth!=reference || arc!=lastArc ||
        lastYaw!=museumOrbit.yaw || lastPitch!=museumOrbit.pitch;
    lastArc=arc;
    if (modelChanged || museumOrbit.needsLayout || lastScroll!=std::lround(museumOrbit.scroll) ||
        lastController!=controllerHints || lastPS!=playStation()) {
        lastPS=playStation();
        exhibit.rect(0,modelChanged ? 0 : 227,432,designHeight,RGB(17,24,21));
        if (modelChanged) {
            exhibit.rect(8,8,424,9,RGB(156,135,86));
            exhibit.label(info->title.c_str(),12,13,420,32,exhibit.title,RGB(239,224,184),DT_CENTER);
            exhibit.rect(16,50,416,226,RGB(31,39,34));
        }
        exhibit.museumText(*info,museumOrbit.scroll,museumOrbit.scrollMax);
        museumOrbit.needsLayout=false;
        exhibit.rect(17,327,415,328,RGB(106,96,73));
        exhibit.museumFooter(controllerHints,museumOrbit.scrollMax>0);
        GdiFlush();
        if (modelChanged) {
            const PreviewBackdrop room{pixels,int(width),int(width),int(height)};
            draw_museum_inspection(museumExhibit,exhibit.bits+size_t(exhibit.px(51))*exhibit.w+exhibit.px(17),
                                   exhibit.w,exhibit.px(398),exhibit.px(174),museumOrbit.yaw,museumOrbit.pitch,&room);
        }
        lastId=museumExhibit;lastWidth=reference;lastYaw=museumOrbit.yaw;lastPitch=museumOrbit.pitch;
        lastController=controllerHints;lastScroll=int(std::lround(museumOrbit.scroll));
    }
    const unsigned top=(height-exhibit.h)/2;
    for (int y=0;y<exhibit.h;++y)
        std::copy_n(exhibit.bits+y*exhibit.w,exhibit.w,pixels+size_t(top+y)*width+(width-exhibit.w)/2);
}
void paintMenus(uint32_t *pixels, unsigned width, unsigned height, bool fading) {
    if (!width || !height) return;
    static Panel panel;
    static bool wasCostumes=false;
    int w, top;
    bool coverRetail;
    {
        std::unique_lock<std::mutex> lock(guard);
        if (story_museum_active() && museumOpening.active() && !visible.load() &&
            *guest<unsigned>(0x16d5d0)==1 && *guest<unsigned>(0x160f64)==3 &&
            !*guest<unsigned>(0x163d21c) && !*guest<unsigned>(0x16379ac)) {
            // Cover the first native camera submission as well as the frames
            // between the script handoff and the visitor taking control.
            const float elapsed=museumOpening.elapsed;
            lock.unlock();
            museum_entry::draw(pixels,int(width),int(height),elapsed);
            return;
        }
        if(visible.load() && page==Page::codes && !fading) {
            magazine::paint(pixels,width,height);
            return;
        }
        survival::Spread pages;
        if (!fading && survival::readBook(pages)) {
            const bool controller=controllerHints;
            const unsigned elapsed=pageInput.present(xbox_HostNowNs()/1000000);
            const bool waiting=pageInput.waiting;
            lock.unlock();
            leaves::paint(pixels,int(width),int(height),pages,controller,elapsed,waiting);
            return;
        }
        if (quickReference.load() && page==Page::spells && !fading) {
            leaves::paintSpells(pixels,int(width),int(height),controllerHints,revision);
            return;
        }
        const bool wardrobeVisible=visible.load() && page==Page::costumes && !fading;
        if (wardrobeVisible!=wasCostumes) {
            frame_interpolation_reset();
            wasCostumes=wardrobeVisible;
        }
        if (!visible.load()) {
            if (!fading && museumReady()) {
                paintMuseum(pixels,width,height);
                return;
            }
            const StoryHudNotice notice=story_hud_notice();
            if (notice.progress>=0) paintSkipPrompt(pixels,width,height,notice);
            else if (notice.text && !fading) paintStoryNotice(pixels,width,height,notice);
            if (!fading && portal.inReach && portal.phase==PortalPhase::idle && wardrobe_vortex_visible())
                paintWardrobePrompt(pixels,width,height);
            if (fading) return;
            if ((survivalStatus.wave || survivalStatus.speedAlpha || survivalStatus.strengthAlpha) && playable() &&
                playerHasControl(playerActor()) && !cinematicCameraActive() &&
                !(*guest<uint8_t>(0x162c9a8) & 8)) {
                if (survivalStatus.wave) paintSurvival(pixels,width,height);
                else {
                    // Leave the original Arcade score and clock in place.
                    const int size=MulDiv(36,std::min(height,width*3/4),720);
                    paintScrollEffects(pixels,width,height,width/5,MulDiv(height,19,100),
                                       size,survivalStatus);
                }
            }
            // Scripted shots can leave Ash's input actor attached. The retail
            // cinematic state spans the fades, camera shots and handoff.
            if (miniMap && playable() && !cinematicCameraActive() &&
                !(*guest<uint8_t>(0x162c9a8) & 8) && playerHasControl(playerActor()) && gameMap.ready()) {
                const int side=MulDiv(std::min(width,height),33,200);
                if (side>=24) {
                    const int hudWidth = std::min<int>(width, MulDiv(height,16,9));
                    const int right = int(width)-hudWidth/10;
                    gameMap.draw(pixels,width,right-side,height/5,side,side,true);
                }
            }
            return;
        }
        if (fading) return;
        coverRetail = page == Page::costumes;
        const int designWidth = page == Page::map ? 850 : 750;
        const int referenceWidth = std::min<int>(int(width)-12, MulDiv(designWidth,height,720));
        w = referenceWidth;
        if (page==Page::map)
            w += std::max(0,int(width)-MulDiv(height,16,9))*2/3;
        if (referenceWidth<90) return;
        if (coverRetail) {
            const CostumeView view{row,extraCostumes,equippedAsh.load(),controllerHints,
                                   revision,previewStart,achievements::costumeProgress()};
            const PreviewBackdrop backdrop{portal.phase==PortalPhase::choosing ? pixels : nullptr,
                                           int(width),int(width),int(height)};
            // The window owns the bitmap. Let the guest poll input and finish its
            // next frame while the window draws this immutable wardrobe snapshot.
            lock.unlock();
            if (!panel.resize(w,389,referenceWidth)) return;
            if (!panel.current || panel.version!=view.revision) frame_interpolation_reset();
            panel.drawCostumes(view,xbox_HostNowNs(),backdrop);
            top=(int(height)-panel.h)/2;
        } else {
            if (!panel.resize(w,0,referenceWidth)) return;
            top=page==Page::map ? 0 : (int(height)-panel.h)/2;
            const bool changed=page==Page::achievements && panel.drawnAchievements!=achievements::unlocked();
            if (!panel.current || panel.version!=revision || changed) panel.drawNotebook();
            if (page==Page::map) {
                const uint64_t now=xbox_HostNowNs();
                if (!mapInkStart) mapInkStart=now;
                const int step=int(std::min<uint64_t>(34,(now-mapInkStart)/33333333ull));
                panel.animateShopping(step);
            }
        }
    }
    int inset = (static_cast<int>(width)-w)/2;
    if (coverRetail) {
        // Avoid showing the retail title and prompts behind the replacement page.
        constexpr uint32_t border=0xff040b06u;
        std::fill_n(pixels,size_t(top)*width,border);
        std::fill(pixels+size_t(top+panel.h)*width,pixels+size_t(height)*width,border);
        for (int y=0;y<panel.h;++y) {
            uint32_t *line=pixels+size_t(top+y)*width;
            std::fill(line,line+inset,border);
            std::fill(line+inset+w,line+width,border);
        }
    } else {
        // The underlying retail menu paints its own controller instructions
        // here. The centered overlay supplies the active device's footer.
        const unsigned fadeTop=height*78/100, nativeFooter=height*83/100;
        for (size_t i=0; i<size_t(fadeTop)*width; ++i)
            pixels[i] = (pixels[i]&0xff000000u) | ((pixels[i]&0x00fcfcfcu)>>2);
        for (unsigned y=fadeTop;y<nativeFooter;++y) {
            const unsigned gain=64*(nativeFooter-y)/(nativeFooter-fadeTop);
            uint32_t *scanline=pixels+size_t(y)*width;
            for (unsigned x=0;x<width;++x) {
                uint32_t c=scanline[x];
                scanline[x]=0xff000000u|((((c&0xff00ff)*gain)>>8)&0xff00ff)|
                            ((((c&0xff00)*gain)>>8)&0xff00);
            }
        }
        std::fill(pixels+size_t(nativeFooter)*width,pixels+size_t(width)*height,0xff000000u);
    }
    for (int y=0; y<panel.h; ++y)
        memcpy(pixels+(top+y)*width+inset,panel.bits+y*w,w*sizeof(uint32_t));
}
// Composite the banner after every menu or HUD pass, including result screens.
void paint(uint32_t *pixels, unsigned width, unsigned height) {
    const unsigned light=story_scene_brightness();
    // A pickup, notebook or chapter handoff can suspend controller updates.
    // Let the device gain finish the same fade as the visible image.
    game_audio_scene_gain(light);
    if (light) paintMenus(pixels,width,height,light<256);
    if (light<256) {
        const size_t count=size_t(width)*height;
        if (!light) std::fill_n(pixels,count,0xff000000u);
        else for (size_t i=0;i<count;++i) {
            const unsigned c=pixels[i];
            pixels[i]=0xff000000u|((((c&0xff00ff)*light)>>8)&0xff00ff)|((((c&0xff00)*light)>>8)&0xff00);
        }
        return;
    }
    if (width<100 || height<60) return;
    const uint64_t now=xbox_HostNowNs();
    const int id=achievements::notification(now);
    static Panel banner;
    static int presented=-1;
    static uint64_t started=0;
    if (id<0) { presented=-1; return; }
    const int w=std::min<int>(width-16,MulDiv(402,height,720));
    std::lock_guard<std::mutex> lock(guard);
    if (w<80 || !banner.resize(w,86)) return;
    if (presented!=id) {
        presented=id; started=now; banner.current=false;
        game_audio_play_achievement(std::min(1.f,*guest<uint8_t>(0x163c6f8)/254.f));
    }
    if (!banner.current) banner.unlockBanner(id);
    const int margin=std::min<int>(width-w,std::max(4,banner.px(16)));
    const int x=width-w-margin;
    const float slide=1.f-std::min(1.f,(now-started)/220000000.f);
    // Retail result screens place their input prompts along the lower edge.
    const bool menu=visible.load() || *guest<uint32_t>(0x16379ac);
    const int rise=int(banner.h*slide*slide);
    const int y=menu ? margin-rise : int(height)-banner.h-margin+rise;
    for (int line=std::max(0,-y);line<banner.h && y+line<int(height);++line) {
        // Small notches keep the paper edge visible over bright scenes.
        const int notch=(line*86/banner.h)%19;
        const int left=notch<3 ? banner.px(3-notch) : 0;
        const int right=notch>15 ? banner.px(notch-15) : 0;
        memcpy(pixels+size_t(y+line)*width+x+left,banner.bits+line*w+left,(w-left-right)*sizeof(uint32_t));
    }
}
} // namespace

namespace {
struct AudioSelection {
    int volume;
    bool mute, background, ashley;
    GameAudioDevice device;
};
AudioSelection audioEntry;

std::string deviceLabel() {
    std::string name;
    for (wchar_t c : activeDevice.name) {
        if (name.size() >= 19) { name += "..."; break; }
        name += c >= 32 && c < 127 && c != '/' && c != '\\' ? char(c) : ' ';
    }
    return name;
}
}

extern "C" int recomp_window_mode(void) { return xbox_FramebufferWindowMode(); }
extern "C" unsigned recomp_subtitle_percent(void) { return unsigned(subtitlePercent.load()); }

extern "C" int recomp_show_costumes(void) { return showCostumes.load(); }

extern "C" int recomp_teleport_count() {
    std::lock_guard<std::mutex> lock(guard);
    return outskirts ? 4 : 3;
}
extern "C" const char *recomp_choose_teleport(unsigned index) {
    std::lock_guard<std::mutex> lock(guard);
    const uint32_t actor = hasStart && *guest<uint32_t>(0x163d21c) &&
                           *guest<uint32_t>(0x1634b44) == 0x20 ? playerActor() : 0;
    if (!actor) return "Load a level to teleport";
    if (index == 0) {
        memcpy(mark.data(),guest<float>(actor+0x98),sizeof mark);
        hasMark = true;
        return "Bookmark set";
    }
    if (index == 1 && !hasMark) return "Set a bookmark first";
    if (index == 3 && !outskirts) return "Station unavailable";
    pending = index == 1 ? Move::recall : index == 2 ? Move::start : Move::station;
    resumeActor = actor;
    return "Resume to teleport";
}
extern "C" const char *recomp_button_name(unsigned index) {
    if (playStation() && index>=12 && index<16) {
        if (index==12) return "\x15 Options";
        if (index==13) return promptStyle.load()==PAD_DUALSENSE ? "\x16 Create" : "\x16 Share";
        return index==14 ? "@ L3" : "@ R3";
    }
    return index < std::size(buttons) ? buttons[index] : "";
}
extern "C" unsigned recomp_bound_button(unsigned logical) {
    std::lock_guard<std::mutex> lock(guard);
    return logical < std::size(buttons) ? sourceButton(logical) : 0;
}
extern "C" void recomp_bind_button(unsigned logical, unsigned physical) {
    std::lock_guard<std::mutex> lock(guard);
    if (logical >= std::size(buttons) || physical >= std::size(buttons)) return;
    const auto other = buttonMap.find(defaultMap[physical]);
    std::swap(buttonMap[logical],buttonMap[other]);
    saveSetting(L"ButtonMap",buttonMap);
}

extern "C" void recomp_settings_label(int section, int index, char *out, size_t size) {
    std::lock_guard<std::mutex> lock(guard);
    const char *on = "On", *off = "Off";
    std::string value;
    const char *name = "";
    if (section == SETTINGS_AUDIO) {
        switch (index) {
        case 0: name = "Master Volume"; break;
        case 1: name = "FX Volume"; break;
        case 2: name = "Music Volume"; break;
        case 3: name = "Mute"; value = muted ? on : off; break;
        case 4: name = "Output"; value = deviceLabel(); break;
        case 5: name = "Audio Focus"; value = audioAway ? "Keep playing" : "Mute when away"; break;
        case AUDIO_ASHLEY_VOICE: name = "Ashley Voice"; value = ashleyVoice.load() ? "Ashley" : "Ash"; break;
        }
    } else if (section == SETTINGS_DISPLAY) {
        const int fov = fovOffset.load();
        switch (index) {
        case DISPLAY_PRESET:
            name="Graphics Preset"; value=canResize && canPace ? profileNames[graphicsProfile.load()] : "Unavailable"; break;
        case DISPLAY_RESOLUTION: {
            name = "Resolution";
            value = canResize ? resolutions[resolution.load()].label : "Unavailable";
            break;
        }
        case DISPLAY_WINDOW_MODE: {
            static constexpr const char *names[]{"Windowed","Borderless","Fullscreen"};
            name = "Window Mode"; value = names[recomp_window_mode()]; break;
        }
        case DISPLAY_FRAME_RATE: name = "Frame Rate"; value = canPace ? std::to_string(rates[frameRate.load()]) + " fps" : "Unavailable"; break;
        case DISPLAY_VSYNC: { name = "VSync"; int sync = gpu_present_get_vsync(); value = sync < 0 ? "Unavailable" : sync ? on : off; break; }
        case DISPLAY_FOV: name = "Field of View"; value = fov ? (fov > 0 ? "+" : "") + std::to_string(fov) + " deg" : "Original"; break;
        case DISPLAY_SUBTITLE_SCALE: {
            constexpr const char *sizes[]={"0.75x","1x","1.25x","1.5x","1.75x","2x"};
            static_assert(std::size(sizes)==1+(maxSubtitlePercent-minSubtitlePercent)/subtitleStep);
            name="Subtitle Scale"; value=sizes[(subtitlePercent.load()-minSubtitlePercent)/subtitleStep]; break;
        }
        case DISPLAY_ANTIALIAS: name = "Anti-aliasing"; value = !canPace ? "Unavailable" : antialias.load() ? "FXAA" : off; break;
        case DISPLAY_TEXTURE_FILTER: {
            const int level = textureFilter.load();
            name = "Texture Filtering";
            value = !canPace ? "Unavailable" : level == 1 ? "Original" : std::to_string(level) + "x";
            break;
        }
        case DISPLAY_REFLECTIONS: name = "Reflections"; value = !canPace ? "Unavailable" : reflections.load() ? on : off; break;
        case DISPLAY_FOCUS: name = "Game Focus"; value = gameAway ? "Keep running" : "Pause when away"; break;
        case DISPLAY_MOVIES: name = "Movie Framing"; value = fillMovies.load() ? "Fill" : "Fit"; break;
        }
    } else if (section == SETTINGS_GROOVY) {
        constexpr const char *names[] = {"Teleport", "Appearance"};
        static_assert(std::size(names)==GROOVY_ROWS);
        name = names[index];
    } else if (section == SETTINGS_TELEPORT) {
        constexpr const char *names[] = {"Set bookmark here", "Return to bookmark", "Return to load position", "TV station gates"};
        name = names[index];
    } else if (section == SETTINGS_APPEARANCE) {
        switch (index) {
        case APPEARANCE_ART: name="AI + Upscaled Art"; value=enhancedArt.load() ? on : off; break;
        case APPEARANCE_COSTUMES: name="Show Costumes"; value=showCostumes.load() ? on : off; break;
        case APPEARANCE_LIGHTING: name="Lighting"; value=enhancedLighting.load() ? "Enhanced" : "Original"; break;
        }
    } else if (section == SETTINGS_REMAP) {
        constexpr const char *names[] = {"Invert Camera X", "Invert Camera Y", "Movement Stick", "Button Prompts", "Button Bindings", "Restore Original Controls"};
        name = index == REMAP_STICK ? "@ Movement Stick" : names[index];
        if (index == REMAP_INVERT_X) value = invertCameraX.load() ? on : off;
        if (index == REMAP_INVERT_Y) value = invertCameraY.load() ? on : off;
        if (index == REMAP_STICK) value = swapSticks ? "Right" : "Left";
        if (index == REMAP_PROMPTS) value = promptMode==PROMPT_PS ? "PlayStation" : promptMode==PROMPT_XBOX ? "Xbox" : "Auto";
    } else if (section == SETTINGS_BINDINGS || section == SETTINGS_ASSIGN) {
        name = recomp_button_name(index);
    } else {
        constexpr const char *names[] = {"Mini Map","Audio","Vibration","Controller","Display"};
        if (index >= 0 && index < int(std::size(names))) name = names[index];
        if (index == 0) value = miniMap ? on : off;
    }
    // The native cursor trail copies the complete row into a 32-byte sprite record.
    std::snprintf(out,std::min<size_t>(size,32),"%s%s%s",name,value.empty() ? "" : "   ",value.c_str());
}

extern "C" int recomp_vibration_preference(int original) {
    return vibrationPreference<0 ? original : vibrationPreference;
}

extern "C" void recomp_confirm_vibration(int enabled) {
    vibrationPreference=enabled!=0;
    saveSetting(L"Vibration",enabled?L"1":L"0");
    if (!enabled) ed_rumble_set(0,0);
}

extern "C" unsigned recomp_settings_master_level() {
    std::lock_guard<std::mutex> lock(guard);
    return unsigned(masterLevel);
}

extern "C" void recomp_settings_audio_begin() {
    std::lock_guard<std::mutex> lock(guard);
    restoreOutput();
    audioEntry = {masterLevel,muted,audioAway,ashleyVoice.load(),activeDevice};
}
extern "C" void recomp_settings_audio_end(int cancel) {
    std::lock_guard<std::mutex> lock(guard);
    if (cancel) {
        masterLevel = audioEntry.volume;
        muted = audioEntry.mute;
        audioAway = audioEntry.background;
        ashleyVoice = audioEntry.ashley;
        if (activeDevice.id != audioEntry.device.id && game_audio_select(audioEntry.device)) activeDevice = audioEntry.device;
        game_audio_volume(masterLevel / 255.f,muted);
        game_focus_policy(audioAway,gameAway);
    }
    saveSetting(L"MasterLevel",std::to_wstring(masterLevel));
    saveSetting(L"MasterVolume",std::to_wstring((masterLevel*100 + 127)/255));
    saveSetting(L"Mute",muted ? L"1" : L"0");
    saveSetting(L"BackgroundAudio",audioAway ? L"1" : L"0");
    saveSetting(L"AshleyVoice",ashleyVoice.load() ? L"1" : L"0");
    saveSetting(L"OutputDevice",activeDevice.id);
}

extern "C" void recomp_settings_adjust(int section, int index, int direction) {
    std::lock_guard<std::mutex> lock(guard);
    auto cycle = [direction](int selected, int count) { return (selected + count + direction) % count; };
    if (section == SETTINGS_AUDIO) {
        switch (index) {
        case 0: {
            // Same two units per held input update as the retail FX and Music sliders.
            const int level = std::max(0,std::min(255,masterLevel + 2*direction));
            if (level != masterLevel) {
                masterLevel = level;
                game_audio_volume(masterLevel / 255.f,muted);
            }
            break;
        }
        case 3: muted = !muted; game_audio_volume(masterLevel / 255.f,muted); break;
        case 4: {
            auto outputs = game_audio_devices();
            if (outputs.empty()) break;
            auto it = std::find_if(outputs.begin(),outputs.end(),[](const auto &d){return d.id == activeDevice.id;});
            int current = it == outputs.end() ? 0 : int(it-outputs.begin());
            const auto &device = outputs[cycle(current,int(outputs.size()))];
            if (game_audio_select(device)) activeDevice = device;
            break;
        }
        case 5: audioAway = !audioAway; game_focus_policy(audioAway,gameAway); break;
        case AUDIO_ASHLEY_VOICE: {
            const bool enabled = !ashleyVoice.load();
            // Prepare on the menu thread before the mixer can see the change.
            if (enabled && ashley_costume(equippedAsh.load())) recomp_prepare_ashley_voice();
            ashleyVoice = enabled;
            break;
        }
        }
    } else if (section == SETTINGS_DISPLAY) {
        switch (index) {
        case DISPLAY_PRESET:
            if (canResize && canPace) selectGraphicsProfile(cycle(graphicsProfile.load(),customProfile+1));
            break;
        case DISPLAY_RESOLUTION:
            if (canResize) setRenderResolution(cycle(resolution.load(),int(std::size(resolutions))));
            break;
        case DISPLAY_WINDOW_MODE:
            xbox_FramebufferRequestWindowMode(cycle(recomp_window_mode(),FB_FULLSCREEN+1));
            break;
        case DISPLAY_FRAME_RATE:
            if (canPace) {
                frameRate = cycle(frameRate.load(),int(std::size(rates)));
                saveSetting(L"FrameRate", std::to_wstring(rates[frameRate.load()]));
            }
            break;
        case DISPLAY_VSYNC: {
            int sync = gpu_present_get_vsync();
            if (sync >= 0) { gpu_present_set_vsync(!sync); saveSetting(L"VSync",sync ? L"0" : L"1"); }
            break;
        }
        case DISPLAY_FOV: fovOffset = std::max(minFovOffset,std::min(maxFovOffset,fovOffset.load()+direction)); saveSetting(L"FovOffset",std::to_wstring(fovOffset.load())); break;
        case DISPLAY_SUBTITLE_SCALE: {
            const int current=subtitlePercent.load();
            const int next=std::max(minSubtitlePercent,std::min(maxSubtitlePercent,current+direction*subtitleStep));
            if (next!=current) {
                subtitlePercent=next;
                saveSetting(L"SubtitleScale",std::to_wstring(next));
            }
            break;
        }
        case DISPLAY_ANTIALIAS: if (canPace) { antialias = !antialias.load(); saveSetting(L"AntiAliasing",antialias ? L"1" : L"0"); } break;
        case DISPLAY_TEXTURE_FILTER:
            if (canPace) {
                const auto current = std::find(textureFilterLevels.begin(),textureFilterLevels.end(),textureFilter.load());
                const int next = textureFilterLevels[cycle(int(current-textureFilterLevels.begin()),int(textureFilterLevels.size()))];
                textureFilter = next;
                saveSetting(L"TextureFiltering",std::to_wstring(next));
            }
            break;
        case DISPLAY_REFLECTIONS: if (canPace) { reflections = !reflections.load(); saveSetting(L"Reflections",reflections ? L"1" : L"0"); } break;
        case DISPLAY_FOCUS: gameAway = !gameAway; game_focus_policy(audioAway,gameAway); saveSetting(L"BackgroundGameplay",gameAway ? L"1" : L"0"); break;
        case DISPLAY_MOVIES: fillMovies = !fillMovies.load(); saveSetting(L"FillMovies",fillMovies ? L"1" : L"0"); break;
        }
        if ((index==DISPLAY_RESOLUTION && canResize) ||
            (canPace && (index==DISPLAY_ANTIALIAS || index==DISPLAY_TEXTURE_FILTER || index==DISPLAY_REFLECTIONS)))
            manualGraphics();
    } else if (section == SETTINGS_APPEARANCE) {
        switch (index) {
        case APPEARANCE_ART: setSwitch(enhancedArt,L"EnhancedArt",!enhancedArt.load()); manualGraphics(); break;
        case APPEARANCE_COSTUMES: setSwitch(showCostumes,L"ShowCostumes",!showCostumes.load()); break;
        case APPEARANCE_LIGHTING: toggleLighting(); break;
        }
    } else if (section == SETTINGS_REMAP) {
        switch (index) {
        case REMAP_INVERT_X: setSwitch(invertCameraX,L"InvertCameraX",!invertCameraX.load()); break;
        case REMAP_INVERT_Y: setSwitch(invertCameraY,L"InvertCameraY",!invertCameraY.load()); break;
        case REMAP_STICK:
            swapSticks = !swapSticks;
            saveSetting(L"SwapSticks",swapSticks ? L"1" : L"0");
            break;
        case REMAP_PROMPTS:
            promptMode=cycle(promptMode,3);
            saveSetting(L"ButtonPrompts",std::to_wstring(promptMode));
            updatePromptStyle();
            break;
        case REMAP_RESTORE:
            promptMode=PROMPT_AUTO;
            saveSetting(L"ButtonPrompts",L"0");
            updatePromptStyle();
            buttonMap = defaultMap; swapSticks = false;
            saveSetting(L"ButtonMap",buttonMap); saveSetting(L"SwapSticks",L"0");
            setSwitch(invertCameraX,L"InvertCameraX",originalInvertX);
            setSwitch(invertCameraY,L"InvertCameraY",originalInvertY);
            break;
        }
    } else if (section == SETTINGS_PAUSE && index == 0) {
        miniMap = !miniMap;
        saveSetting(L"MiniMap",miniMap ? L"1" : L"0");
    }
}


float museum_reveal_light() { return crownLight.load(); }

extern "C" int recomp_museum_camera(int simulationUpdate) {
    if (!museumReady() || !museumAtEntrance) return 0;
    const auto actor=playerActor();
    const float *position=guest<float>(actor+0x98);
    if (museumGalleryStep) {
        // The retail movement pass can push the actor out of a former exhibit.
        // Give the camera and sector selection the gallery position after that pass.
        memcpy(guest<float>(actor+0x88),museumPosition.data(),sizeof museumPosition);
        memcpy(guest<float>(actor+0x98),museumPosition.data(),sizeof museumPosition);
        position=museumPosition.data();
    }
    float *eye=guest<float>(0x1651da0), *target=guest<float>(0x1651db8);
    if (simulationUpdate) {
        // Keep the previous pose current while the visitor owns the camera.
        // View-matrix submissions can occur twice in one simulation tick.
        std::copy_n(eye,3,eye+3);
        std::copy_n(target,3,target+3);
        std::copy_n(position,3,guest<float>(0x1651de8));
        std::copy_n(guest<float>(0x1645658),16,guest<float>(0x1651d60));
    }
    float *back=guest<float>(0x1651dd0),*up=guest<float>(0x1651ddc);
    back[0]=-std::sin(museumYaw);back[1]=0;back[2]=std::cos(museumYaw);
    up[0]=up[2]=0;up[1]=1;
    if (crownReveal.onDisplay()) {
        crownReveal.view(eye,target,back);
        return 1;
    }
    const float horizontal=64.f*std::cos(museumPitch);
    // Lean over the chest as the player looks down. Keep the horizon
    // steady while walking and stay inside the clearance at the rails.
    const float lean=0.20f*smoothFraction((-museumPitch-.30f)/1.20f);
    eye[0]=position[0]-lean*back[0];
    eye[1]=position[1]+12.f;
    eye[2]=position[2]-lean*back[2];
    target[0]=eye[0]-horizontal*back[0];
    target[1]=eye[1]+64.f*std::sin(museumPitch);
    target[2]=eye[2]-horizontal*back[2];
    return 1;
}
// Work on the frame queue's copied matrices only. The retail actor can
// still turn into a strafe without swinging the torso through the lens.
extern "C" void recomp_museum_body(uint32_t row) {
    if (!museumAtEntrance) return;
    const uint32_t matrix=*guest<uint32_t>(row),palette=*guest<uint32_t>(row+12);
    if (!matrix || !palette) return;
    float *world=guest<float>(matrix);
    const float scale=world[5];
    if (!(scale>.5f && scale<2.f)) return;
    const float s=std::sin(museumYaw),c=std::cos(museumYaw);
    world[0]=c*scale; world[2]=s*scale;
    world[8]=s*scale; world[10]=-c*scale;
    world[1]=world[4]=world[6]=world[9]=0.f;
    // Keep the collision centre inside the guest's visibility cone. Put the
    // rest of the lean in the view of the body, away from walls and rails.
    const float *eye=guest<float>(0x1651da0);
    const float setback=1.56f+.022f*fovOffset.load(std::memory_order_relaxed);
    world[12]=eye[0]-setback*s;
    world[13]=eye[1]-12.f;
    world[14]=eye[2]+setback*c;
    const bool stairs=museumStairs::active(museumPosition);
    museumVisitor.pose(guest<float>(palette),[&](float x,float z) {
        if (!stairs || museumPosition[1]<=48.f || museumPosition[1]>=87.f) return 0.f;
        Point p=museumPosition;
        if (!museumStairs::step(p,world[12]+scale*(x*c+z*s),world[14]+scale*(x*s-z*c))) return 0.f;
        // Each tread is one unit high. Round the smooth stair ramp up to
        // its tread, blending only across the lip. Keep the camera smooth.
        const float height=std::min(87.f,p[1]+.18f);
        const float base=std::floor(height);
        return (base+smoothFraction((height-base)/.34f)-world[13])/scale;
    });
}
extern "C" void recomp_museum_stride(uint32_t actor) {
    if (!museumAtEntrance || !museumReady() || actor!=playerActor()) return;
    // Feed the same first-person stride to the original lobby collision solver.
    // Inside a rebuilt gallery its own collision mesh has already resolved it.
    const float step=*guest<float>(0x1628150);
    const float scale=(!museumGalleryStep && step>0) ? 1.f/step : 0.f;
    float dz=museumMotion.stepZ;
    if (!museumGalleryStep && dz<0.f) {
        // Limit the intended displacement before the retail collision and
        // trigger passes. Keep tangential motion free along the ropes.
        const float *pos=guest<float>(actor+0x98);
        if (museumStaffLane(pos[0]) || museumStaffLane(pos[0]+museumMotion.stepX))
            dz=std::max(dz,std::min(0.f,staffStop-pos[2]));
    }
    *guest<float>(actor+0xA4)=museumMotion.stepX*scale;
    *guest<float>(actor+0xAC)=dz*scale;
    *guest<float>(actor+0xD4)=*guest<float>(actor+0xDC)=0.f;
}
extern "C" int recomp_player_view_visible() {
    // The pause frontend and notebook can draw many frames without a level tick.
    return !visible.load() && playerHasControl(playerActor()) && !cinematicCameraActive() &&
        *guest<uint32_t>(0x16d5d0)==1 && !(*guest<uint8_t>(0x162c9a8)&8);
}
bool wardrobe_vortex_visible() {
    return vortexVisible.load(std::memory_order_relaxed) && recomp_player_view_visible();
}
bool wardrobe_vortex_frame(WardrobeVortex &frame) {
    std::lock_guard<std::mutex> lock(guard);
    if (!portal.floor || !wardrobe_vortex_visible()) return false;
    frame.center=*portal.floor;
    frame.center[1]+=7.2f;
    frame.pull=vortexPull();
    frame.time=portal.clock;
    frame.openness=portal.presence.openness();
    const float sinceExit=(portal.elapsed-revealAt)/.72f;
    frame.burst=portal.phase==PortalPhase::changing && sinceExit>0 && sinceExit<1 ?
        std::sin(sinceExit*3.14159265f) : 0.f;
    return true;
}
extern "C" int recomp_wardrobe_holds_world() { return wardrobeHoldsWorld.load(std::memory_order_relaxed); }
extern "C" int recomp_wardrobe_pose(int16_t *joints,int16_t saved[WARDROBE_POSE_SHORTS]) {
    std::lock_guard<std::mutex> lock(guard);
    if (portal.phase!=PortalPhase::changing || portal.owner!=playerActor()) return 0;
    std::copy_n(joints,WARDROBE_POSE_SHORTS,saved);
    const float t=portal.elapsed;
    const float brace=motionBeat(t,0.f,yankAt,.47f), drag=motionBeat(t,.12f,.67f,revealAt);
    const float kick=motionBeat(t,revealAt,1.49f,landAt), land=motionBeat(t,1.66f,1.99f,releaseAt);
    // Compose a local pitch and roll with the current animation. The last three
    // shorts of each joint are its original scale and stay with the sampled key.
    auto tilt=[&](int bone,float pitch,float roll) {
        const float cp=std::cos(.5f*pitch),sp=std::sin(.5f*pitch);
        const float cr=std::cos(.5f*roll),sr=std::sin(.5f*roll);
        const float a=sp*cr,b=-sp*sr,c=cp*sr,d=cp*cr;
        int16_t *q=joints+7*bone;
        const float x=q[0],y=q[1],z=q[2],w=q[3];
        auto pack=[](float component) { return int16_t(std::max(-32767L,std::min(32767L,std::lround(component)))); };
        q[0]=pack(w*a+x*d+y*c-z*b);
        q[1]=pack(w*b-x*c+y*d+z*a);
        q[2]=pack(w*c+x*b-y*a+z*d);
        q[3]=pack(w*d-x*a-y*b-z*c);
    };
    tilt(2,.13f*brace-.22f*drag+.16f*kick+.20f*land,.09f*drag-.07f*kick);
    tilt(3,.09f*brace-.11f*drag+.09f*land,-.11f*drag+.08f*kick);
    tilt(5,-.16f*brace+.19f*drag-.12f*kick-.14f*land,.11f*drag);
    tilt(9,-.23f*brace-.38f*drag+.12f*kick,.25f*brace+.51f*drag+.33f*kick);
    tilt(10,-.36f*brace+.26f*drag-.22f*land,.18f*drag);
    tilt(28,-.15f*brace+.31f*drag-.26f*kick,-.21f*brace-.43f*drag-.28f*kick);
    tilt(29,-.26f*brace+.22f*drag-.24f*land,-.12f*kick);
    tilt(32,-.14f*brace+.36f*drag-.46f*kick-.27f*land,.12f*drag);
    tilt(33,.22f*brace+.48f*drag+.28f*kick+.55f*land,0.f);
    tilt(34,-.17f*drag-.17f*land,0.f);
    tilt(36,-.20f*brace+.17f*drag+.34f*kick-.31f*land,-.09f*kick);
    tilt(37,.29f*brace+.26f*drag+.57f*kick+.61f*land,0.f);
    tilt(38,-.17f*kick-.21f*land,0.f);
    return 1;
}
extern "C" uint32_t recomp_wardrobe_transform_player(float original[16]) {
    if (!recomp_wardrobe_holds_world()) return 0;
    std::lock_guard<std::mutex> lock(guard);
    if (portal.phase!=PortalPhase::changing || !portal.floor || portal.owner!=playerActor()) return 0;
    const Point &floor=*portal.floor;
    const float pull=vortexPull(), age=portal.elapsed;
    const float out=smoothFraction((age-revealAt)/(landAt-revealAt));
    const float flight=std::sin(3.14159265f*out), ease=1.f-pull;
    const float brace=motionBeat(age,0.f,yankAt,.45f), settle=motionBeat(age,1.74f,1.99f,releaseAt);
    const float scale=std::max(.002f,ease), turn=1.72f*pull+.31f*flight-.085f*settle;
    const float lean=-.27f*std::sin(3.14159265f*pull)+.28f*flight+.06f*brace-.055f*settle;
    const float c=std::cos(turn),s=std::sin(turn),cl=std::cos(lean),sl=std::sin(lean);
    float *world=guest<float>(portal.owner+0x58);
    std::copy_n(world,16,original);
    for (unsigned i=0;i<12;i+=4) {
        const float x=original[i],y=original[i+1],z=original[i+2];
        const float tipped=cl*x-sl*y;
        world[i]=(tipped*c+z*s)*scale;
        world[i+1]=(sl*x+cl*y)*scale;
        world[i+2]=(z*c-tipped*s)*scale;
    }
    const float dx=floor[0]-original[12], dz=floor[2]-original[14];
    // Pull toward the eye, with a sideways curve on the return and a short hop.
    const float bend=.17f*std::sin(3.14159265f*pull)*(out>0 ? -1.f : 1.f);
    const float travel=pull-.032f*brace-.045f*settle;
    world[12]=original[12]+dx*travel-dz*bend;
    world[13]=original[13]+(floor[1]+7.2f-original[13])*pull+3.1f*flight-.30f*settle;
    world[14]=original[14]+dz*travel+dx*bend;
    return portal.owner;
}
extern "C" void recomp_wardrobe_restore_player(uint32_t actor,const float original[16]) {
    if (actor) std::copy_n(original,16,guest<float>(actor+0x58));
}
extern "C" int recomp_player_controls_active() {
    std::lock_guard<std::mutex> lock(guard);
    return !survival_reading() && !visible.load() && !wardrobeHoldsWorld.load() && playable() && playerHasControl(playerActor());
}

extern "C" int recomp_interpolate_view(void) {
    std::lock_guard<std::mutex> lock(guard);
    if (survival_reading()) return false;
    if (visible.load()) return page==Page::costumes;
    if (story_museum_active()) return museumAtEntrance && !museumExhibit && museumReady();
    if (cinematicCameraActive() && *guest<uint32_t>(0x16d5d0)==1 && !*guest<uint32_t>(0x163d21c))
        return true;
    return playable() && playerHasControl(playerActor());
}

// Only the manual cameras consume these values. The same stick also selects
// melee directions, which must keep their physical orientation.
extern "C" void recomp_camera_look(float *x, float *y) {
    if (cinematicCameraActive()) return;
    if (invertCameraX.load() != originalInvertX) *x = -*x;
    if (invertCameraY.load() != originalInvertY) *y = -*y;
}

extern "C" int recomp_test_ash_quip_pressed() {
    static const bool enabled = std::getenv("RECOMP_TEST_ASH_QUIP") != nullptr;
    if (!enabled) return false;
    static bool held = false;
    const bool down = xbox_FramebufferKeyDown(VK_F8) != 0;
    const bool pressed = down && !held;
    held = down;
    return pressed && recomp_player_controls_active();
}

extern "C" void nv2a_set_skin_deformation(int (*enabled)(),void (*apply)(float (*)[4]));
extern "C" void recomp_debug_init(const wchar_t *settingsDirectory) {
    nv2a_set_skin_deformation([]() -> int {return cheats.load()&CHEAT_HEADS;},cheat_head_vertex);
    readSettings(settingsDirectory);
    game_focus_init();
    game_audio_init_achievement();
    game_audio_init_wardrobe();
    xbox_InputSetPlayerOneReader(ed_poll_pad);
    xbox_InputSetPadFilter(filterGameplayPad);
    xbox_FramebufferSetOverlay(paint);
}
extern "C" int recomp_debug_antialias() { return antialias.load(); }
extern "C" unsigned recomp_texture_filtering() { return textureFilter.load(std::memory_order_relaxed); }
extern "C" int recomp_debug_reflections() { return reflections.load(); }
extern "C" int recomp_reference_holds_world() { return quickReference.load(); }
extern "C" void recomp_debug_open_map_page(void) {
    std::lock_guard<std::mutex> lock(guard);
    waitForAcceptRelease = waitForStickCenter = true;
    visible.store(true);
    changePage(Page::map,0);
    ++revision;
}
extern "C" CodeSound recomp_take_code_sound() {
    return magazine::sound.exchange(CODE_SILENT);
}
extern "C" void recomp_debug_open_codes() {
    std::lock_guard<std::mutex> lock(guard);
    magazine::sound=CODE_SILENT;
    magazine::menu={};
    magazine::menu.known=GetPrivateProfileIntW(L"Groovy",L"LearnedCodes",0,settingsPath.c_str()) & codes::valid;
    magazine::menu.active=cheats.load();
    magazine::held=0;magazine::release=true;
    magazine::physical={};magazine::hits.clear();
    xbox_FramebufferTakeLeftClick();
    xbox_FramebufferMenuKeys(1);
    changePage(Page::codes,0);
    visible=true;
    ++revision;
}
extern "C" void recomp_debug_open_achievements() {
    std::lock_guard<std::mutex> lock(guard);
    waitForAcceptRelease = waitForStickCenter = true;
    visible.store(true);
    achievementFilter = AchievementFilter::all;
    changePage(Page::achievements,0);
    ++revision;
}
extern "C" void recomp_debug_open_costumes() {
    std::lock_guard<std::mutex> lock(guard);
    waitForAcceptRelease = true;
    waitForStickCenter = true;
    visible.store(true);
    changePage(Page::costumes, equippedAsh.load());
    ++revision;
}
extern "C" unsigned recomp_debug_cheats() { return cheats.load(); }
extern "C" int recomp_enhanced_art() { return enhancedArt.load(); }
extern "C" int recomp_enhanced_lighting() { return enhancedLighting.load(std::memory_order_relaxed); }
extern "C" int recomp_use_ashley_voice(AshCostume costume) {
    return ashley_costume(costume) && ashleyVoice.load();
}
extern "C" AshCostume recomp_debug_ash_costume() { return equippedAsh.load(); }
extern "C" int recomp_debug_medieval_ash() { return equippedAsh.load() == ASH_MEDIEVAL; }
extern "C" void recomp_debug_set_extra_costumes(int count) {
    std::lock_guard<std::mutex> lock(guard);
    extraCostumes = std::min(int(ASH_COSTUME_COUNT)-1, std::max(0, count));
    ++revision;
}
extern "C" uint32_t recomp_debug_world_lens(uint32_t focalBits, float unit, unsigned height) {
    const int offset = fovOffset.load(std::memory_order_relaxed);
    // This call site updates the stage camera. Read the current setting even
    // when a trigger temporarily owns Ash or game input is blocked by a popup.
    if (!offset || !height || !(unit > 0) || cinematicCameraActive() ||
        *guest<uint32_t>(0x16d5d0)!=1) return focalBits;
    float focal;
    memcpy(&focal,&focalBits,sizeof focal);
    if (!(focal > 0) || !std::isfinite(focal)) return focalBits;
    // The retail renderer computes fovY = 2 * atan(height / (2 * unit * focal)).
    constexpr float radians = 0.01745329252f;
    float halfHeight = 0.5f * height / unit;
    const float authored = std::atan(halfHeight / focal);
    float halfAngle = authored + offset * radians * 0.5f;
    if (offset>0) {
        const auto size=recomp_display_size();
        const float aspect=float(size.width)/std::max(1u,size.height);
        const float horizontal=std::atan(aspect*std::tan(authored));
        halfAngle=std::min(halfAngle,std::atan(std::tan(std::min(80.f*radians,horizontal+4.f*radians))/aspect));
        halfAngle=std::max(authored,halfAngle);
    }
    focal = halfHeight / std::tan(std::max(5.f*radians, std::min(65.f*radians, halfAngle)));
    memcpy(&focalBits,&focal,sizeof focal);
    return focalBits;
}
extern "C" RecompDisplaySize recomp_display_size() {
    const unsigned height = resolutions[resolution.load()].height;
    if (height == 480) return {640,480};
    const unsigned client = xbox_FramebufferClientExtent();
    // 21:9 monitors include 2560x1080, 3440x1440 and 3840x1600.
    const unsigned minWidth = height*16/9, maxWidth = height*12/5;
    const unsigned width = HIWORD(client) ? 2u*MulDiv(height,LOWORD(client),2*HIWORD(client)) : minWidth;
    return {std::max(minWidth,std::min(width,maxWidth)),height};
}
extern "C" int recomp_movie_fill() { return fillMovies.load(); }
extern "C" int recomp_frontend_click(float *x, float *y) {
    if (visible.load() && page==Page::codes) return 0;
    const unsigned click = xbox_FramebufferTakeLeftClick();
    if (!click || visible.load()) return 0;
    const unsigned client = xbox_FramebufferClientExtent();
    const float width = LOWORD(client), height = HIWORD(client);
    const auto render = recomp_display_size();
    const float scale = std::min(width / render.width, height / render.height);
    if (scale <= 0) return 0;
    const float pictureHeight = render.height * scale;
    const float menuWidth = std::min(render.width * scale, pictureHeight * (16.f / 9.f));
    *x = .5f + (LOWORD(click) - .5f - width * .5f) / menuWidth;
    *y = .5f + (HIWORD(click) - .5f - height * .5f) / pictureHeight;
    return 1;
}
extern "C" unsigned recomp_debug_frame_rate() { return rates[frameRate.load()]; }
extern "C" void recomp_debug_enable_video(int widescreen) {
    std::lock_guard<std::mutex> lock(guard);
    canResize = widescreen != 0; canPace = true;
    if (const char *target = std::getenv("RECOMP_TARGET_FPS")) {
        char *end;
        long fps = std::strtol(target, &end, 10);
        if (end != target && !*end && fps >= rates[0] && fps <= rates[std::size(rates)-1])
            frameRate.store(nearestRateIndex(int(fps)));
    }
    ++revision;
}

extern "C" int recomp_controller_prompts() {
    return controllerHints.load();
}
extern "C" int recomp_take_menu_shortcut(int screen) {
    const int pending = menuShortcut.load();
    if (pending >= MENU_PAUSE_GROOVY && screen != 0x20) return 0;
    return pending ? menuShortcut.exchange(0) : 0;
}
extern "C" void recomp_native_menu_input(int mode) { nativeMenuInput = mode; }
extern "C" int recomp_prompt_style() { return promptStyle.load(); }
extern "C" int recomp_remap_icons_active() { return nativeMenuInput.load() >= 2 || !controllerHints.load(); }

extern "C" void recomp_debug_input(XBOX_INPUT_STATE *state) {
    enum { toggle=1, up=2, down=4, select=8, back=16, left=32, right=64, prevTab=128, nextTab=256, filter=512, prevPage=1024, nextPage=2048 };
    constexpr int engageStick = 16000, releaseStick = 8500;
    static unsigned previous;
    static bool draining;
    static WORD nativeStickButton;
    static bool wasPaused;
    std::lock_guard<std::mutex> lock(guard);
    updatePromptStyle();
    // Resume stops drawing the frontend without building a new screen. The
    // last screen ID can still be Pause, so release its stick-to-D-pad routing
    // on the first unpaused poll, before handling shortcuts or museum input.
    const bool paused=*guest<unsigned>(0x163d21c)!=0;
    if (wasPaused && !paused) {
        nativeMenuInput=0;
        nativeStickButton=0;
        if (!visible.load()) waitForStickCenter=false;
    }
    wasPaused=paused;
    // The native Vibration screen (22) plays a short preview when switched on.
    const bool silencePause=paused && *guest<unsigned>(0x1634b44)!=0x16;
    ed_rumble_block(ED_RUMBLE_MENU, silencePause || visible.load() || survival_reading() ||
                    wardrobeHoldsWorld.load() || nativeNotebookOpen());
    const unsigned desktopActivity=xbox_FramebufferDesktopActivity();
    if (desktopActivity!=previousDesktopActivity) setControllerHints(false);
    previousDesktopActivity=desktopActivity;
    restoreOutput();
    auto &pad = state->Gamepad;
    bool enter = xbox_FramebufferKeyDown(VK_RETURN) != 0;
    static unsigned previousDesktopButtons=0, previousPadButtons=0;
    const unsigned desktopButtons=xbox_FramebufferDesktopButtonPresses();
    unsigned padButtons=pad.wButtons;
    for (unsigned i=0;i<8;++i)
        if (pad.bAnalogButtons[i]>30) padButtons |= 1u << (16+i);
    const unsigned newButtons=padButtons & ~previousPadButtons;
    const bool pressed=desktopButtons!=previousDesktopButtons || newButtons!=0;
    const bool mapPress=(newButtons & XBOX_GAMEPAD_DPAD_RIGHT)!=0;
    const bool spellsPress=(newButtons & XBOX_GAMEPAD_DPAD_DOWN)!=0;
    previousDesktopButtons=desktopButtons;
    previousPadButtons=padButtons;
    if (visible.load() && page==Page::codes) {
        magazine::input();
        draining=true;
        waitForStickCenter=true;
        previous=0;
        memset(&pad,0,sizeof pad);
        return;
    }
    if (storySpellShortcut) {
        if (*guest<int32_t>(0x163d374)<0) {
            storySpellShortcut=false;
        } else if (nativeNotebookOpen()) {
            // Only the shortcut page gets the second-tap toggle. Leave
            // the native Left/Right page turns and B exit intact.
            // The book samples the pad more than once per frame. Keep
            // the exit pressed until release, never on the opening hold.
            if (spellsPress) closeStorySpell=true;
            if (!(pad.wButtons&XBOX_GAMEPAD_DPAD_DOWN)) closeStorySpell=false;
            if (closeStorySpell || xbox_FramebufferKeyDown(VK_ESCAPE)) {
                pad.wButtons &= ~XBOX_GAMEPAD_DPAD_DOWN;
                pad.bAnalogButtons[XBOX_BUTTON_B]=255;
            }
            return;
        }
    }
    static bool readingLast=false,releaseBook=false;
    bool book=survival_reading()!=0;
    if (book || readingLast || releaseBook) {
        const int x=pad.sThumbLX,y=pad.sThumbLY;
        using Input=survival::PageInput;
        const int limit=(pageInput.held&(Input::previous|Input::next)) ? releaseStick : engageStick;
        const bool prev=xbox_FramebufferKeyDown(VK_UP) || xbox_FramebufferKeyDown(VK_LEFT) ||
            (pad.wButtons & (XBOX_GAMEPAD_DPAD_UP|XBOX_GAMEPAD_DPAD_LEFT)) || y>limit || x<-limit;
        const bool next=xbox_FramebufferKeyDown(VK_DOWN) || xbox_FramebufferKeyDown(VK_RIGHT) ||
            (pad.wButtons & (XBOX_GAMEPAD_DPAD_DOWN|XBOX_GAMEPAD_DPAD_RIGHT)) || y<-limit || x>limit;
        const bool take=enter || pad.bAnalogButtons[XBOX_BUTTON_A]>30;
        const bool again=xbox_FramebufferKeyDown('R') || pad.bAnalogButtons[XBOX_BUTTON_X]>30;
        const unsigned keys=(prev ? Input::previous : 0) | (next ? Input::next : 0) |
                            (take ? Input::take : 0) | (again ? Input::reroll : 0);
        const unsigned edge=book ? pageInput.poll(xbox_HostNowNs()/1000000,keys) : 0;
        if (!book) pageInput=Input{};
        readingLast=book;
        releaseBook=!book && (take || again);
        if (book && edge) {
            using survival::Action;
            if (edge&Input::take) {
                survival::Spread offer;
                if (survival::readBook(offer) && survival::turnPage(Action::take)) {
                    if (offer.twoLeft()) pageInput.waitForRelease();
                    const auto &entry=survival::page(offer.choices[offer.selected].power);
                    game_audio_take_page(equippedAsh.load(),entry.grade==survival::Grade::legendary,effectsVolume());
                }
            } else if ((edge&Input::reroll) || next!=prev) {
                const auto action=(edge&Input::reroll) ? Action::reroll : next ? Action::next : Action::previous;
                if (survival::turnPage(action)) game_audio_page_turn(effectsVolume());
            }
        }
        memset(&pad,0,sizeof pad);
        return;
    }
    const unsigned skipButtons=((enter || (pad.wButtons & XBOX_GAMEPAD_START)) ? STORY_INPUT_CONSUME_START : 0) |
                               (pad.bAnalogButtons[XBOX_BUTTON_A]>30 ? STORY_INPUT_CONSUME_ACCEPT : 0);
    const int cinematicInput=story_cutscene_input(skipButtons,pressed);
    if (cinematicInput==STORY_INPUT_TRANSITION) {
        memset(&pad,0,sizeof(pad));
        return;
    }
    if (cinematicInput & STORY_INPUT_CONSUME_START) {
        pad.wButtons &= ~XBOX_GAMEPAD_START;
        enter=false;
    }
    if (cinematicInput & STORY_INPUT_CONSUME_ACCEPT) pad.bAnalogButtons[XBOX_BUTTON_A]=0;
    static bool heldUse=false;
    const bool use=pad.bAnalogButtons[XBOX_BUTTON_Y]>30 || xbox_FramebufferKeyDown('V');
    const bool usePressed=use && !heldUse;
    heldUse=use;
    if (portal.phase!=PortalPhase::idle && nativeNotebookOpen()) {
        endPortal();
        draining=false;
    }
    if (portal.phase==PortalPhase::changing) {
        // Drain the selection button until release even across the landing frame.
        draining=enter || pad.wButtons || pad.bAnalogButtons[XBOX_BUTTON_A]>30 || use;
        memset(&pad,0,sizeof pad);
        return;
    }
    if (usePressed && portal.inReach && !draining && wardrobe_vortex_visible()) {
        portal.phase=PortalPhase::choosing;
        portal.owner=playerActor();
        wardrobeHoldsWorld.store(true);
        vortexVisible.store(false);
        waitForAcceptRelease=waitForStickCenter=true;
        visible.store(true);
        changePage(Page::costumes,equippedAsh.load());
        ++revision;
        game_audio_portal_greeting(equippedAsh.load(),effectsVolume());
        memset(&pad,0,sizeof pad);
        return;
    }
    static bool previousInspect, previousClose, previousLightingKey;
    const bool lightingPressed=xbox_FramebufferKeyDown(VK_F7)!=0;
    const bool switchLighting=lightingPressed && !previousLightingKey;
    previousLightingKey=lightingPressed;
    if (museumReady() && !visible.load()) {
        if (museumOpening.active()) {
            // A held confirm from Extras must not skip or inspect an exhibit.
            museumSkipHeld=skipButtons;
            if (museumOpening.elapsed>.35f && (newButtons & ((1u<<(16+XBOX_BUTTON_A))|XBOX_GAMEPAD_START))) {
                if (museumOpening.elapsed>=museum_entry::latch) game_audio_museum_door(0.f);
                museumOpening.elapsed=museum_entry::duration;
            }
            previousInspect=pad.bAnalogButtons[XBOX_BUTTON_A]>30 || xbox_FramebufferKeyDown(VK_F6);
            previousClose=pad.bAnalogButtons[XBOX_BUTTON_B]>30 || xbox_FramebufferKeyDown(VK_ESCAPE);
            museumMotion={};
            memset(&pad,0,sizeof pad);
            return;
        }
        // Carry the button release across the handoff, including a natural finish.
        museumSkipHeld &= skipButtons;
        if (museumSkipHeld & STORY_INPUT_CONSUME_START) {
            pad.wButtons &= ~XBOX_GAMEPAD_START;
            enter=false;
        }
        if (museumSkipHeld & STORY_INPUT_CONSUME_ACCEPT) pad.bAnalogButtons[XBOX_BUTTON_A]=0;
        if (switchLighting && !museumExhibit && !paused) toggleLighting();
        const bool inspect=xbox_FramebufferKeyDown(VK_F6) || pad.bAnalogButtons[XBOX_BUTTON_A]>30;
        const bool close=xbox_FramebufferKeyDown(VK_ESCAPE) || pad.bAnalogButtons[XBOX_BUTTON_B]>30;
        if (crownReveal.active() || crownReveal.armed) {
            if ((inspect && !previousInspect) || (close && !previousClose))
                crownReveal.skip();
            previousInspect=inspect;
            previousClose=close;
            museumMotion={};
            memset(&pad,0,sizeof pad);
            return;
        }
        const bool wasOpen=museumExhibit!=0;
        if (inspect && !previousInspect && !wasOpen) {
            museumExhibit=museum_aimed_exhibit(guest<float>(0x1651da0),guest<float>(0x1651db8));
            museumOrbit={};
            if (const auto *entry=museum_exhibit(museumExhibit)) {
                fprintf(stderr,"[MUSEUM] Inspect %ls\n",entry->title.c_str());
                if (entry->recollection)
                    game_audio_museum_recollection(entry->recollection,effectsVolume());
            }
        }
        if (close && !previousClose) closeMuseumExhibit();
        previousInspect=inspect;
        previousClose=close;
        if (wasOpen || museumExhibit) {
            float x=pad.sThumbRX/32768.f,y=pad.sThumbRY/32768.f;
            float read=-pad.sThumbLY/32768.f;
            if (xbox_FramebufferKeyDown(VK_PRIOR)) read=-1;
            if (xbox_FramebufferKeyDown(VK_NEXT)) read=1;
            if (xbox_FramebufferKeyDown(VK_LEFT)) x=-1;
            if (xbox_FramebufferKeyDown(VK_RIGHT)) x=1;
            if (xbox_FramebufferKeyDown(VK_UP)) y=1;
            if (xbox_FramebufferKeyDown(VK_DOWN)) y=-1;
            museumOrbit.update(x,y,read);
            museumMotion={};
            memset(&pad,0,sizeof pad);
            return;
        }
        const int16_t raw[]={pad.sThumbLX,pad.sThumbLY,pad.sThumbRX,pad.sThumbRY};
        museumMotion.readSticks(raw);
    } else {
        previousInspect=previousClose=false;
        closeMuseumExhibit();
        if (museumAtEntrance) museumMotion={};
    }
    // This is the merged keyboard, mouse and controller state. The tour has
    // consumed look and inspect above. Only Start and the lobby gait belong
    // to the guest. In particular, never pass triggers, spells or inventory.
    // The native pause menu and frontend still need their full controls.
    if (story_museum_active() && *guest<unsigned>(0x16d5d0)==1 &&
        !paused && !visible.load() && !draining) {
        XBOX_GAMEPAD visitor{};
        if (museumReady()) {
            visitor.wButtons=pad.wButtons & XBOX_GAMEPAD_START;
            if (!museumGalleryStep) {
                visitor.sThumbLX=pad.sThumbLX;
                visitor.sThumbLY=pad.sThumbLY;
            }
        }
        pad=visitor;
        return;
    }
    const int x = pad.sThumbLX, y = pad.sThumbLY;
    const int extent = std::max(std::abs(x), std::abs(y));
    const bool wasVisible = visible.load();
    if (extent <= releaseStick) waitForStickCenter = false;
    if (!wasVisible && waitForStickCenter) {
        pad.sThumbLX = 0;
        pad.sThumbLY = 0;
    }
    const unsigned thumbs = XBOX_GAMEPAD_LEFT_THUMB | XBOX_GAMEPAD_RIGHT_THUMB;
    unsigned keys = 0;
    if (xbox_FramebufferKeyDown(VK_F1) || (!mappedStickChord && (pad.wButtons & thumbs)==thumbs)) keys |= toggle;
    mappedStickChord = false;
    if (!wasVisible && !draining) {
        if (keys & toggle) {
            const bool inGame = playable() && playerHasControl(playerActor()) && !cinematicCameraActive();
            if (!(previous & toggle)) menuShortcut = inGame ? MENU_PAUSE_GROOVY : MENU_GROOVY;
            previous = toggle;
            memset(&pad,0,sizeof pad);
        } else {
            previous = 0;
            // Open on this input poll, without synthesizing Start. Never
            // steal a held direction from a conversation, inventory or reward.
            if ((mapPress || spellsPress) && (!mapPress || gameMap.ready()) &&
                !nativeMenuInput.load() && !menuShortcut.load() &&
                playable() && playerHasControl(playerActor()) && !cinematicCameraActive() &&
                !*guest<unsigned>(0x16041d8) && !story_museum_active() &&
                *guest<int16_t>(playerActor()+0x110)>0 && portal.phase==PortalPhase::idle) {
                if (!mapPress && requestStorySpell()) {
                    memset(&pad,0,sizeof pad);
                    return;
                }
                changePage(mapPress ? Page::map : Page::spells,0);
                previous=back|select|down|right;
                waitForStickCenter=extent>releaseStick;
                quickReference=true;
                visible=true;
                ++revision;
                memset(&pad,0,sizeof pad);
                return;
            }
        }
        if (menuShortcut.load()==MENU_PAUSE_GROOVY && playerHasControl(playerActor()))
            pad.wButtons |= XBOX_GAMEPAD_START;
        if (!keys && nativeMenuInput.load()) {
            // On the retail pause screen Enter remains Start (resume).
            if (nativeMenuInput.load()!=3 && enter) {
                pad.wButtons &= ~XBOX_GAMEPAD_START;
                pad.bAnalogButtons[XBOX_BUTTON_A] = 255;
            }
            if (xbox_FramebufferKeyDown(VK_ESCAPE)) pad.bAnalogButtons[XBOX_BUTTON_B] = 255;
            if (extent <= releaseStick) nativeStickButton = 0;
            if (!nativeStickButton && extent >= engageStick && !waitForStickCenter) {
                if (std::abs(x)>std::abs(y)) nativeStickButton = x<0 ? XBOX_GAMEPAD_DPAD_LEFT : XBOX_GAMEPAD_DPAD_RIGHT;
                else nativeStickButton = y<0 ? XBOX_GAMEPAD_DPAD_DOWN : XBOX_GAMEPAD_DPAD_UP;
            }
            // Keep the direction present across every controller poll until
            // the stick centers. The frontend consumes its own button edges.
            pad.wButtons |= nativeStickButton;
            pad.sThumbLX = pad.sThumbLY = 0;
        } else nativeStickButton = 0;
        return;
    }
    if (xbox_FramebufferKeyDown(VK_UP) || (pad.wButtons & XBOX_GAMEPAD_DPAD_UP)) keys |= up;
    if (xbox_FramebufferKeyDown(VK_DOWN) || (pad.wButtons & XBOX_GAMEPAD_DPAD_DOWN)) keys |= down;
    if (xbox_FramebufferKeyDown(VK_LEFT) || (pad.wButtons & XBOX_GAMEPAD_DPAD_LEFT)) keys |= left;
    if (xbox_FramebufferKeyDown(VK_RIGHT) || (pad.wButtons & XBOX_GAMEPAD_DPAD_RIGHT)) keys |= right;
    if (pad.bAnalogButtons[XBOX_BUTTON_BLACK]>30) keys |= prevTab;
    if (pad.bAnalogButtons[XBOX_BUTTON_WHITE]>30) keys |= nextTab;
    if (enter || pad.bAnalogButtons[XBOX_BUTTON_A]>30) keys |= select;
    if (wasVisible && page==Page::achievements) {
        if (xbox_FramebufferKeyDown(VK_TAB)) keys |= filter;
        // Separate press and release thresholds keep a held analog trigger on one page.
        if (pad.bAnalogButtons[XBOX_BUTTON_LTRIGGER] > ((previous & prevPage) ? 18 : 40)) keys |= prevPage;
        if (pad.bAnalogButtons[XBOX_BUTTON_RTRIGGER] > ((previous & nextPage) ? 18 : 40)) keys |= nextPage;
    }
    if (xbox_FramebufferKeyDown(VK_ESCAPE) || pad.bAnalogButtons[XBOX_BUTTON_B]>30) keys |= back;
    // The retail frontend has already used A to open this submenu. Consume
    // that press until release before allowing it to change the first option.
    if (waitForAcceptRelease) {
        waitForAcceptRelease = (keys & select) != 0;
        if (waitForAcceptRelease) previous |= select;
    }
    unsigned edge = keys & ~previous; previous = keys;
    // Take one step along the dominant axis per tilt. A diagonal or a held
    // stick must not skip tabs or carry a move into a newly opened submenu.
    if (wasVisible && !waitForStickCenter && extent >= engageStick) {
        waitForStickCenter = true;
        if (!(keys & (left|right|up|down))) {
            if (std::abs(x) > std::abs(y)) edge |= x < 0 ? left : right;
            else edge |= y < 0 ? down : up;
        }
    }
    const bool quick=wasVisible && quickReference.load();
    const bool closeMap=wasVisible && page==Page::map && (mapPress || (newButtons & XBOX_GAMEPAD_START));
    const bool closeSpells=quick && page==Page::spells && (spellsPress || (newButtons & XBOX_GAMEPAD_START));
    if (wasVisible && (edge || closeMap || closeSpells || mapPress || spellsPress)) {
        if (closeMap || closeSpells || (edge & (back|toggle))) {
            quickReference=false;
            if (portal.phase==PortalPhase::choosing) endPortal();
            visible.store(false);
        } else if (quick) {
            if (spellsPress && requestStorySpell()) {
                quickReference=false;
                visible=false;
            } else if (spellsPress) changePage(Page::spells,0);
            else if (mapPress && gameMap.ready()) changePage(Page::map,0);
        } else if (page==Page::achievements && (edge & filter)) {
            cycleAchievementFilter(xbox_FramebufferKeyDown(VK_SHIFT) ? -1 : 1);
        } else if (page==Page::achievements && (edge & (prevTab|nextTab))) {
            if ((keys & (prevTab|nextTab)) != (prevTab|nextTab))
                cycleAchievementFilter((edge & nextTab) ? 1 : -1);
        } else if (page==Page::achievements && (edge & (prevPage|nextPage|left|right))) {
            if ((keys & (prevPage|nextPage)) != (prevPage|nextPage))
                row=std::max(0,std::min(row+((edge & (nextPage|right)) ? 5 : -5),rows()-1));
        } else if ((edge & (up|down))) {
            const int count = rows();
            if (count > 0) row = (std::min(row,count-1) + ((edge & down) ? 1 : -1) + count) % count;
            if (page==Page::costumes) previewStart=xbox_HostNowNs();
        }
        else if (edge & select) choose();
        ++revision;
    }
    // Consume key-up too. Enter doubles as the title's Start button and A
    // fires actions. Neither should leak into gameplay when the panel closes.
    const bool isVisible = visible.load();
    if (wasVisible != isVisible) waitForStickCenter = extent > releaseStick;
    draining = isVisible || keys || (pad.wButtons & (thumbs|XBOX_GAMEPAD_START));
    memset(&state->Gamepad,0,sizeof state->Gamepad);
}

extern "C" void recomp_debug_level_begin() {
    std::lock_guard<std::mutex> lock(guard);
    endPortal();
    portal={};
    vortexVisible.store(false);
    achievements_level_begin();
    if (cheat_gameplay(cheats.load())) {
        achievements_mark_assisted();
        survival_mark_cheats();
    }
    gameMap.reset();
    museumAtEntrance=false;
    museumOpening={};
    museumSkipHeld=0;
    if (crownReveal.onDisplay()) game_audio_stop_museum_reveal();
    crownReveal={};
    crownLight=0;
    museumVisitor={};
    museumMotion={};
    museumGalleryStep=false;
    closeMuseumExhibit();
    museumYaw=museumPitch=0.f;
    recomp_reset_camera_tilt();
    lastPlayable = 0; hasStart = hasMark = outskirts = false; pending = Move::none; resumeActor = 0;
    menuShortcut = 0;
    survivalStatus={};
    storySpellShortcut=false;
    if (quickReference.exchange(false)) visible=false;
    nativeMenuInput = false;
    ++revision;
}

extern "C" float recomp_debug_level_step(float step) {
    std::lock_guard<std::mutex> lock(guard);
    if (quickReference.load()) return step; // skip portal, challenge clocks and map sampling
    const uint32_t actor = playerActor();
    updatePortal(actor,step);
    gameplay::tickChallenges(actor,step,pending!=Move::none);
    survivalStatus=survival::counters();
    // The camera can track another actor. Only move Ash with the player
    // camera, in the level loop, outside the title's modal/cinematic states.
    if (resumeActor && *guest<uint32_t>(0x163d21c)) return step;
    if (!playerHasControl(actor) || (resumeActor && actor != resumeActor)) {
        lastPlayable = 0; pending = Move::none; resumeActor = 0; return step;
    }
    gameplay::sampleAchievements(actor);
    Point position;
    memcpy(position.data(),guest<float>(actor+0x98),sizeof position);
    if (!std::all_of(position.begin(),position.end(),[](float x){return std::isfinite(x);}) ||
        (position[0]==0 && position[2]==0)) { lastPlayable = 0; pending = Move::none; resumeActor = 0; return step; }
    if (museumReady()) {
        bool syncPosition=true;
        if (!museumAtEntrance) {
            museumPosition={1176.f,48.f,1332.f};
            museum_position_moon();
            museumAtEntrance=true;
            crownReveal.armed=achievements::crownRevealPending();
        } else if (!museumGalleryStep && museumWithinHub(position)) {
            museumPosition=position;
            syncPosition=false;
        }
        if (museumOpening.active()) {
            museumMotion={};
            if (museumOpening.advance(step/30.f)) game_audio_museum_door(effectsVolume());
        } else if (crownReveal.armed || crownReveal.active()) {
            museumMotion={};
            crownReveal.tick(step/30.f);
            crownLight=crownReveal.light();
        }
        if (!museumOpening.active() && !museumExhibit && !visible.load() && !crownReveal.active())
            museum_tick_rex(step/30.f,!museumGalleryStep,guest<float>(0x1651da0),guest<float>(0x1651db8));
        museumMotion.tick(step/30.f);
        const bool stairs=museumStairs::active(museumPosition);
        museumGalleryStep=stairs || museum_gallery_walking(museumPosition[0],museumPosition[2]);
        if (museumGalleryStep) {
            const float dx=museumMotion.stepX,dz=museumMotion.stepZ;
            const int steps=std::max(1,int(std::ceil(std::hypot(dx,dz))));
            for(int i=0;i<steps;++i) {
                const float x=museumPosition[0]+dx/steps,z=museumPosition[2]+dz/steps;
                if (stairs) {
                    if (!museumStairs::step(museumPosition,x,z)) {
                        museumStairs::step(museumPosition,x,museumPosition[2]);
                        museumStairs::step(museumPosition,museumPosition[0],z);
                    }
                } else {
                    if (museum_gallery_passable(x,museumPosition[2])) museumPosition[0]=x;
                    if (museum_gallery_passable(museumPosition[0],z)) museumPosition[2]=z;
                    museumPosition[1]=48;
                }
            }
        }
        museumVisitor.advance(museumPosition[0],museumPosition[2],museumYaw,step/30.f);
        if (!museumGalleryStep && !syncPosition) return step;
        memcpy(guest<float>(actor+0x88),museumPosition.data(),sizeof museumPosition);
        memcpy(guest<float>(actor+0x98),museumPosition.data(),sizeof museumPosition);
        return step;
    }
    const float *eye=guest<float>(0x1651da0), *target=guest<float>(0x1651db8);
    gameMap.update(guest<char>(0x163e5a0),position[0],position[2],target[0]-eye[0],target[2]-eye[2]);
    lastPlayable = xbox_HostNowNs();
    if (!hasStart) {
        start = position; hasStart = true;
        constexpr char townPath[] = "MAPS\\BINXMF\\EDMAP1.BIN";
        outskirts = !_strnicmp(guest<char>(0x163e5a0),townPath,sizeof townPath);
        ++revision;
    }
    if (pending != Move::none) {
        // The station position is on the street side of the locked gates.
        Point dest = pending == Move::recall ? mark : pending == Move::start ? start :
            Point{1506.f,65.27f,1635.f};
        memcpy(guest<float>(actor+0x88),dest.data(),sizeof dest);
        memcpy(guest<float>(actor+0x98),dest.data(),sizeof dest);
        pending = Move::none; resumeActor = 0; ++revision;
    }
    return step;
}
