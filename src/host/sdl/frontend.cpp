#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <algorithm>
#include <array>
#include <atomic>
#include "host/sdl/dialog.h"
#include "costume_preview.h"
#include "cheat_codes.h"
#include "graphics_profiles.h"
#include "costume_catalog.h"
#include "world_lens.h"
#include "ash_voice.h"
#include "game_map.h"
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <mutex>
#include <numeric>
#include "host/host.h"
#include "host/profile.h"
#include "gameplay.h"
#include "teleport.h"
#include "input/keyboard.h"
#include "controller_input.h"
#include "controller_rumble.h"
#include "frontend_settings.h"
#include "game_audio_options.h"
#include "game_focus.h"
#include "input/xinput_xbox.h"
#include "platform/host_time.h"
#include "player_controls.h"
#include "survival_pages.h"

extern "C" {
#include "video_player.h"
int xa2_select_output(const char *);
int xbox_InputControllerType(void);
void nv2a_set_skin_deformation(int (*enabled)(),void (*apply)(float (*)[4]));
}

int host::Dialog::show() {
    xbox_HostWindowCall([](void *context) {
        auto &box = *static_cast<Dialog *>(context);
#if defined(__APPLE__)
        if (box.draw || box.input) {
            host::show_dialog(box);
            return;
        }
#endif
        SDL_MessageBoxData data{};
        data.flags = SDL_MESSAGEBOX_INFORMATION;
        data.title = box.title;
        data.message = box.text.c_str();
        data.numbuttons = box.count;
        data.buttons = box.buttons.data();
        if (SDL_ShowMessageBox(&data, &box.choice) < 0)
            std::fprintf(stderr, "[SDL] %s\n", SDL_GetError());
    }, this);
    return choice;
}

namespace {
using host::Dialog;
host::Path settings;
std::atomic<unsigned> cheats{};
std::atomic<CodeSound> codeSound{CODE_SILENT};
std::atomic<int> nativeMode{};
std::atomic<bool> controllerHints{true};
std::atomic<int> controllerStyle{PAD_XBOX};
uint64_t lastPlayable;
bool menu, swapSticks, invertX, invertY;
constexpr int minCameraSpeed = 50, maxCameraSpeed = 200;
int cameraSpeedX, cameraSpeedY;
int vibration = -1;
unsigned subtitle = 100;
gameplay::Teleport teleport;
int shortcut;
uint64_t shortcutDeadline;
constexpr int rates[] = {0, 30, 60, 90, 120, 240};
int rateIndex;
bool smooth;
int gammaTenths = 10, contrast = 100;
using namespace graphics;
bool accelerated, showCostumes = true, fillMovies;
int profile, fovOffset, promptMode, extraCostumes;
std::atomic<AshCostume> equipped{ASH_ORIGINAL};
std::atomic<int> quality[qualityCount];
GraphicsValues custom = graphicsProfiles[2];
GameMap gameMap;
std::mutex mapLock;
std::atomic<bool> miniMap, drawMap;
std::array<unsigned, CONTROLLER_BUTTONS> bindings;
struct Audio {
    int level = 255;
    bool muted = false;
    bool away = true;
    bool ashley = true;
    std::string output;
} audio, savedAudio;
bool runAway = true;
std::mutex motorLock;
unsigned blocked;

int preference(const wchar_t *key, int fallback, int low, int high) {
    auto value = host::setting(settings, L"Groovy", key);
    if (value.empty()) return fallback;
    wchar_t *end;
    long n = std::wcstol(value.c_str(), &end, 10);
    return *end || n < low || n > high ? fallback : static_cast<int>(n);
}

void save(const wchar_t *key, int value) {
    if (!host::write_setting(settings, L"Groovy", key, std::to_wstring(value)))
        std::fprintf(stderr, "[SDL] Could not save setting %ls\n", key);
}

void loadGraphics() {
    profile = preference(L"GraphicsPreset", accelerated ? 2 : 0, 0, customProfile);
    for (int i = 0; i < qualityCount; ++i) {
        const auto key = L"Custom" + std::wstring(qualityKeys[i]);
        const int high = i == qualityHeight ? 2160 : i == qualityFilter ? 16 : 1;
        custom[i] = preference(key.c_str(), graphicsProfiles[2][i], 0, high);
    }
    if (std::none_of(std::begin(resolutions), std::end(resolutions),
        [](const auto &r) { return r.height == unsigned(custom[qualityHeight]); })) custom[qualityHeight] = 480;
    if (std::find(textureFilterLevels.begin(), textureFilterLevels.end(), custom[qualityFilter])
        == textureFilterLevels.end()) custom[qualityFilter] = 1;
    for (int i = 0; i < qualityCount; ++i)
        quality[i] = profile == customProfile ? custom[i] : graphicsProfiles[profile][i];
}

void applyGraphics(int next, int changed = -1, int value = 0) {
    if (!accelerated) return;
    if (changed >= 0) {
        for (int i = 0; i < qualityCount; ++i) {
            int v = i == changed ? value : quality[i].load();
            if (custom[i] != v) save((L"Custom" + std::wstring(qualityKeys[i])).c_str(), v);
            custom[i] = v;
        }
    }
    profile = next;
    save(L"GraphicsPreset", profile);
    for (int i = 0; i < qualityCount; ++i)
        quality[i] = profile == customProfile ? custom[i] : graphicsProfiles[profile][i];
    const bool wide = recomp_frontend_widescreen();
    *gameplay::guest<uint32_t>(TITLE_DATA(0x163c6e8)) = wide;
    auto &flags = *gameplay::guest<uint32_t>(TITLE_DATA(0x163d224));
    flags = wide ? flags | 0x20000u : flags & ~0x20000u;
}

void changeOutput(const std::string &name) {
    if (xa2_select_output(name.c_str())) audio.output = name;
    else std::fprintf(stderr, "[Audio] Cannot switch output: %s\n", SDL_GetError());
}

void cycleOutput(int direction) {
    std::vector<std::string> names{""};
    for (int i = 0; i < SDL_GetNumAudioDevices(0); ++i)
        if (const char *name = SDL_GetAudioDeviceName(i, 0)) names.emplace_back(name);
    auto it = std::find(names.begin(), names.end(), audio.output);
    int cur = it == names.end() ? 0 : int(it - names.begin());
    changeOutput(names[(cur + direction + int(names.size())) % names.size()]);
}

void mapOverlay(uint32_t *pixels, int width, int height) {
    if (!miniMap || !drawMap || nativeMode) return;
    std::lock_guard<std::mutex> lock(mapLock);
    if (!gameMap.ready()) return;
    int extent = height / 4, pad = height / 32;
    gameMap.draw(pixels, width, width - extent - pad, pad, extent, extent, true);
}

void applyAudio() {
    game_audio_volume(audio.level / 255.f, audio.muted);
    game_focus_policy(audio.away, runAway);
}

void motors(uint16_t left, uint16_t right) {
    XBOX_VIBRATION speeds{left, right};
    xbox_InputSetState(0, &speeds);
}

std::string utf8(const std::wstring &value) {
    char *bytes = SDL_iconv_string("UTF-8", "WCHAR_T", reinterpret_cast<const char *>(value.c_str()),
                                   (value.size() + 1) * sizeof(wchar_t));
    if (!bytes) return "?";
    std::string result(bytes);
    SDL_free(bytes);
    return result;
}

void chooseReward() {
    // Several polls can precede the simulation tick that consumes the choice.
    static uint64_t answered;
    survival::Spread offer;
    if (!survival::readBook(offer) || answered == offer.edition) return;
    Dialog box{"Deadite Survival", "Choose a reward\n"};
    std::array<std::string, 3> titles;
    for (unsigned i = 0; i < offer.choices.size(); ++i) {
        if (i == offer.claimed) continue;
        const auto &page = survival::page(offer.choices[i].power);
        titles[i] = utf8(page.title);
        box.text += "\n" + titles[i] + " — " + page.text + "\n";
        box.add(int(i), titles[i].c_str());
    }
    if (offer.rerolls) box.add(3, "Reroll");
    const int choice = box.show();
    if (choice == 3) {
        if (survival::turnPage(survival::Action::reroll)) answered = offer.edition;
    } else if (choice >= 0) {
        while (offer.selected != unsigned(choice)) {
            if (!survival::turnPage(survival::Action::next)) return;
            offer.move(1);
        }
        if (survival::turnPage(survival::Action::take)) answered = offer.edition;
    }
}

void remap(XBOX_GAMEPAD &pad) {
    if (swapSticks) {
        std::swap(pad.sThumbLX, pad.sThumbRX);
        std::swap(pad.sThumbLY, pad.sThumbRY);
    }
    const auto raw = pad;
    pad.wButtons = 0;
    for (unsigned i = 0; i < bindings.size(); ++i) {
        const unsigned source = bindings[i];
        unsigned pressure = source < 8 ? raw.bAnalogButtons[source] :
            (raw.wButtons & (1u << (source - 8))) ? 255 : 0;
        if (i < 8) pad.bAnalogButtons[i] = static_cast<BYTE>(pressure);
        else if (pressure > 30) pad.wButtons |= 1u << (i - 8);
    }
}
}

void recomp_debug_init(const wchar_t *directory) {
    settings = host::profile_path(directory) / "Boomstick-SDL.ini";
    loadGraphics();
    host_default("RECOMP_VIDEO_WIDESCREEN", recomp_frontend_widescreen() ? "1" : "0");
    nv2a_set_skin_deformation([]() -> int {return cheats.load() & CHEAT_HEADS;},cheat_head_vertex);
    game_audio_init_achievement();
    game_audio_init_wardrobe();
    fovOffset = preference(L"FovOffset", 0, minFovOffset, maxFovOffset);
    showCostumes = preference(L"ShowCostumes", 1, 0, 1);
    fillMovies = preference(L"FillMovies", 0, 0, 1);
    promptMode = preference(L"PromptMode", PROMPT_AUTO, PROMPT_AUTO, PROMPT_PS);
    miniMap = preference(L"MiniMap", 0, 0, 1);
    xbox_FramebufferSetOverlay(mapOverlay);
    xbox_FramebufferRequestWindowMode(preference(L"WindowMode", 0, 0, 2));
    audio.ashley = preference(L"AshleyVoice", 1, 0, 1);
    auto preferred = host::setting(settings, L"Groovy", L"AudioOutput");
    audio.output.assign(preferred.begin(), preferred.end());
    if (!audio.output.empty()) host_default("RECOMP_AUDIO_OUTPUT", audio.output.c_str());
    if (const char *name = std::getenv("RECOMP_AUDIO_OUTPUT")) audio.output = name;
    audio.level = preference(L"MasterLevel", 255, 0, 255);
    audio.muted = preference(L"Muted", 0, 0, 1);
    audio.away = preference(L"AudioAway", 1, 0, 1);
    runAway = preference(L"RunAway", 1, 0, 1);
    vibration = preference(L"Vibration", -1, 0, 1);
    subtitle = preference(L"Subtitle", 100, 75, 200);
    host_default("RECOMP_PRESENT_VSYNC", preference(L"VSync", 1, 0, 1) ? "1" : "0");
    int rate = preference(L"FrameRate", 0, 0, 240);
    if (const char *target = std::getenv("RECOMP_TARGET_FPS")) {
        char *end = nullptr;
        const long fps = std::strtol(target, &end, 10);
        if (end != target && !*end && fps >= 0 && fps <= 240) rate = int(fps);
    }
    auto found = std::find(std::begin(rates), std::end(rates), rate);
    rateIndex = found == std::end(rates) ? 0 : int(found - std::begin(rates));
    xbox_FramebufferSetRate(rates[rateIndex]);
    smooth = preference(L"Smooth", 0, 0, 1);
    gammaTenths = preference(L"GammaTenths", 10, 8, 20);
    contrast = preference(L"Contrast", 100, 80, 120);
    xbox_FramebufferSetPicture(smooth, gammaTenths, contrast);
    invertX = preference(L"InvertX", 0, 0, 1);
    invertY = preference(L"InvertY", 1, 0, 1);
    cameraSpeedX = preference(L"CameraSpeedX", 100, minCameraSpeed, maxCameraSpeed);
    cameraSpeedY = preference(L"CameraSpeedY", 125, minCameraSpeed, maxCameraSpeed);
    swapSticks = preference(L"SwapSticks", 0, 0, 1);
    std::iota(bindings.begin(), bindings.end(), 0);
    auto map = host::setting(settings, L"Groovy", L"ButtonMap");
    auto sorted = map;
    std::sort(sorted.begin(), sorted.end());
    if (sorted == L"0123456789ABCDEF")
        for (unsigned i = 0; i < bindings.size(); ++i)
            bindings[i] = static_cast<unsigned>(sorted.find(map[i]));
    game_focus_init();
    applyAudio();
    achievements_init(directory);
    survival_init(directory);
    story_init(directory);
}

void recomp_debug_open_achievements() {
    auto unlocked = achievements::unlocked();
    unsigned first = 0;
    constexpr unsigned rows = 8;
    for (;;) {
        Dialog box{"Achievements", std::to_string(unlocked.count()) + " / " +
            std::to_string(achievements::count) + " unlocked\n"};
        for (unsigned i = first; i < std::min(first + rows, achievements::count); ++i) {
            const auto &item = achievements::entry(i);
            box.text += unlocked[i] ? "\n✓  " : "\n–  ";
            box.text += item.hidden && !unlocked[i] ? "Hidden" : utf8(item.title);
        }
        if (first) box.add(1, "Previous");
        if (first + rows < achievements::count) box.add(2, "Next");
        box.add(0, "Close");
        const int choice = box.show();
        if (choice <= 0) return;
        if (choice == 1) first -= rows;
        else first += rows;
    }
}

void recomp_debug_open_map_page() {
    std::unique_lock<std::mutex> lock(mapLock);
    if (!gameMap.ready()) {
        lock.unlock();
        Dialog box{"Map","Load a level to view the map."};
        box.add(0,"Close");
        box.show();
        return;
    }
    Dialog box{"Map",utf8(gameMap.title()) + "\n" + utf8(gameMap.scribble())};
    box.width = 696;
    box.height = 448;
    std::vector<uint32_t> paper(box.width*box.height,0xdccaa2);
    gameMap.draw(paper.data(),box.width,0,0,box.width,box.height,false);
    for (auto &note : gameMap.annotations(box.width,box.height))
        box.labels.push_back({note.x,note.y,utf8(note.label)});
    lock.unlock();
    box.draw = [&](uint32_t *pixels,double) { std::copy(paper.begin(),paper.end(),pixels); };
    box.add(0,"Close");
    box.show();
}

unsigned recomp_debug_cheats() { return cheats; }
CodeSound recomp_take_code_sound() { return codeSound.exchange(CODE_SILENT); }
void recomp_debug_open_codes() {
    codes::Menu book;
    book.known = preference(L"LearnedCodes",0,0,codes::valid);
    book.active = cheats;
    for (;;) {
        const auto &tip = codes::tips[book.tip];
        Dialog box{"S-Mart Gamer",utf8(tip.title) + "\n" + utf8(tip.effect) + "\n\nCode  " + tip.word};
        if (book.bad) box.text += "\nThat code was not recognized.";
        if (book.message) box.text += "\n" + utf8(book.message);
        box.add(1,"Previous");
        box.add(2,"Next");
        box.add(3,book.unlocked(book.tip) ? (book.on(book.tip) ? "Disable" : "Enable") : "Enter code");
        box.add(0,"Close");
        int choice = box.show();
        if (choice <= 0) return;
        book.bad = false;
        book.message = nullptr;
        if (choice != 3) {
            book.tip = (book.tip + (choice == 1 ? -1 : 1) + codes::count) % codes::count;
            game_audio_page_turn(*gameplay::guest<uint8_t>(TITLE_DATA(0x163c6f8))/255.f);
        } else if (!book.unlocked(book.tip)) {
            std::string word;
            Dialog input{"Cheat Codes",std::string("S-Mart Gamer     ") + tip.word};
            input.input = &word;
            input.add(1,"Submit");
            input.add(0,"Cancel");
            if (input.show() != 1) continue;
#ifndef __APPLE__
            word = tip.word;
#endif
            book.view = codes::View::entry;
            book.resetWord();
            for (char c : word) book.type(c >= 'a' && c <= 'z' ? c - 32 : c);
            codeSound = book.submit();
            book.view = codes::View::list;
            save(L"LearnedCodes",book.known);
        } else {
            book.row = book.tip;
            codeSound = book.accept();
            cheats = book.active;
            if (cheat_gameplay(book.active) && *gameplay::guest<uint32_t>(TITLE_DATA(0x163d21c))) {
                achievements_mark_assisted();
                survival_mark_cheats();
            }
        }
    }
}

void recomp_quit_to_desktop() {
    if (!SDL_WasInit(SDL_INIT_VIDEO)) std::exit(0);
    SDL_Event event{};
    event.type = SDL_QUIT;
    SDL_PushEvent(&event);
}

int ed_rumble_slot() { return host_pad_connected() ? 0 : -1; }
void ed_rumble_set(uint16_t left, uint16_t right) {
    std::lock_guard<std::mutex> lock(motorLock);
    if (!blocked) motors(vibration ? left : 0, vibration ? right : 0);
}
void ed_rumble_block(unsigned reason, int block) {
    std::lock_guard<std::mutex> lock(motorLock);
    if (block && !blocked) motors(0, 0);
    if (block) blocked |= reason;
    else blocked &= ~reason;
}
void ed_rumble_shutdown() { ed_rumble_block(ED_RUMBLE_MENU, 1); }

void recomp_debug_level_begin() {
    drawMap = false;
    { std::lock_guard<std::mutex> lock(mapLock); gameMap.reset(); }
    lastPlayable = 0;
    teleport = {};
    shortcut = 0;
    achievements_level_begin();
    if (cheat_gameplay(cheats)) { achievements_mark_assisted(); survival_mark_cheats(); }
    recomp_reset_camera_tilt();
}
float recomp_debug_level_step(float step) {
    uint32_t actor = gameplay::playerActor();
    gameplay::tickChallenges(actor, step, teleport.queued());
    if (teleport.waiting()) { drawMap = false; return step; }
    gameplay::Teleport::Point position;
    if (teleport.position(actor, position)) {
        lastPlayable = xbox_HostNowNs();
        gameplay::sampleAchievements(actor);
        teleport.update(actor, position);
        if (!gameplay::cinematicCameraActive()) {
            auto eye = gameplay::guest<float>(TITLE_DATA(0x1651da0));
            auto target = gameplay::guest<float>(TITLE_DATA(0x1651db8));
            std::lock_guard<std::mutex> lock(mapLock);
            gameMap.update(gameplay::guest<char>(TITLE_DATA(0x163e5a0)), position[0], position[2],
                           target[0] - eye[0], target[2] - eye[2]);
            drawMap = true;
        } else drawMap = false;
    } else { drawMap = false; lastPlayable = 0; }
    return step;
}
int recomp_player_controls_active() {
    return lastPlayable && xbox_HostNowNs() - lastPlayable < 180000000ull &&
           !survival_reading() && gameplay::playerHasControl(gameplay::playerActor());
}
int recomp_player_view_visible() { return recomp_player_controls_active(); }
void recomp_camera_look(float *x, float *y) {
    if (gameplay::cinematicCameraActive()) return;
    // The original camera moves the eye around Ash, opposite to the look direction.
    recomp_camera_response(x, y, (invertX ? cameraSpeedX : -cameraSpeedX) / 100.0f,
                                 (invertY ? cameraSpeedY : -cameraSpeedY) / 100.0f);
}

void recomp_debug_input(XBOX_INPUT_STATE *state) {
    int type = xbox_InputControllerType();
    controllerHints = !accelerated || promptMode != PROMPT_AUTO || type != SDL_CONTROLLER_TYPE_UNKNOWN;
    controllerStyle = promptMode == PROMPT_XBOX ? PAD_XBOX : type == SDL_CONTROLLER_TYPE_PS5 ? PAD_DUALSENSE :
        type == SDL_CONTROLLER_TYPE_PS4 || type == SDL_CONTROLLER_TYPE_PS3 || promptMode == PROMPT_PS ? PAD_DS4 : PAD_XBOX;
    auto &pad = state->Gamepad;
    if (survival_reading()) {
        chooseReward();
        pad = {};
        return;
    }
    unsigned held = (pad.wButtons & XBOX_GAMEPAD_START ? STORY_INPUT_CONSUME_START : 0) |
                    (pad.bAnalogButtons[XBOX_BUTTON_A] > 30 ? STORY_INPUT_CONSUME_ACCEPT : 0);
    static unsigned previous;
    int consume = story_cutscene_input(held, (held & ~previous) != 0);
    previous = held;
    if (consume == STORY_INPUT_TRANSITION) { pad = {}; return; }
    if (consume & STORY_INPUT_CONSUME_START) pad.wButtons &= ~XBOX_GAMEPAD_START;
    if (consume & STORY_INPUT_CONSUME_ACCEPT) pad.bAnalogButtons[XBOX_BUTTON_A] = 0;
    static bool wasDown;
    constexpr unsigned sticks = XBOX_GAMEPAD_LEFT_THUMB | XBOX_GAMEPAD_RIGHT_THUMB;
    bool down = xbox_FramebufferKeyDown(XBOX_VK_F1) || (pad.wButtons & sticks) == sticks;
    // The title and options screens accept shortcuts even when they do
    // not request the special pause-menu input mapping.
    if (shortcut && xbox_HostNowNs() > shortcutDeadline) shortcut = 0;
    if (down && !wasDown) {
        if (recomp_player_controls_active() && !gameplay::cinematicCameraActive())
            shortcut = MENU_PAUSE_GROOVY;
        else {
            auto screen = *gameplay::guest<uint32_t>(TITLE_DATA(0x1634b44));
            if (menu || screen == 8 || screen == 9) shortcut = MENU_GROOVY;
        }
        shortcutDeadline = xbox_HostNowNs() + 1500000000ull;
    }
    wasDown = down;
    if (down || shortcut == MENU_PAUSE_GROOVY) {
        pad = {};
        if (shortcut == MENU_PAUSE_GROOVY && gameplay::playerHasControl(gameplay::playerActor()))
            pad.wButtons |= XBOX_GAMEPAD_START;
        return;
    }
    if (!menu && !gameplay::cinematicCameraActive() && recomp_player_controls_active()) remap(pad);
}

void recomp_debug_enable_video(int wide) { accelerated = wide != 0; }
RecompDisplaySize recomp_display_size() {
    unsigned h = accelerated ? unsigned(quality[qualityHeight].load()) : 480;
    if (h <= 480) return {640, 480};
    const auto extent = xbox_FramebufferClientExtent();
    unsigned w = extent & 65535, clientH = extent >> 16;
    unsigned desired = clientH ? 2 * ((h * w + clientH) / (2 * clientH)) : 0;
    return {std::clamp(desired, h * 16 / 9, h * 12 / 5), h};
}
int recomp_frontend_widescreen() { return accelerated && quality[qualityHeight] > 480; }
float recomp_frontend_aspect() {
    const auto size = recomp_display_size();
    return float(size.width) / size.height;
}
int recomp_debug_antialias() { return accelerated && quality[qualityAA]; }
int recomp_debug_reflections() { return accelerated && quality[qualityReflections]; }
unsigned recomp_texture_filtering() { return accelerated ? quality[qualityFilter].load() : 1; }
int recomp_enhanced_art() { return accelerated && quality[qualityArt]; }
int recomp_enhanced_lighting() { return accelerated && quality[qualityLighting]; }
int recomp_movie_fill() { return fillMovies; }
uint32_t recomp_debug_world_lens(uint32_t focal, float unit, unsigned height) {
    return world_lens(focal, unit, height, fovOffset);
}
int recomp_show_costumes() { return showCostumes; }
int recomp_use_ashley_voice(AshCostume costume) { return ashley_costume(costume) && audio.ashley; }
AshCostume recomp_debug_ash_costume() { return equipped.load(); }
int recomp_debug_medieval_ash() { return equipped == ASH_MEDIEVAL; }
void recomp_debug_set_extra_costumes(int count) {
    extraCostumes = std::clamp(count, 0, int(ASH_COSTUME_COUNT) - 1);
    int saved = preference(L"Outfit", 0, 0, extraCostumes);
    if (achievements::costumeProgress().available.test(saved)) {
        equipped = AshCostume(saved);
        if (recomp_use_ashley_voice(equipped.load())) recomp_prepare_ashley_voice();
    }
}
void recomp_debug_open_costumes() {
    int selected = equipped.load();
    const auto progress = achievements::costumeProgress();
    for (;;) {
        auto outfit = AshCostume(selected);
        const bool unlocked = progress.available.test(selected);
        Dialog box{"Costumes", utf8(wardrobe::outfits[selected])};
        if (outfit == equipped) box.text += "  (equipped)";
        box.text += "\n\n" + utf8(unlocked ? wardrobe::outfitDescriptions[selected] :
            wardrobe::costumeRequirement(outfit, progress));
        box.width = 272;
        box.height = 340;
        box.animated = true;
        box.draw = [=](uint32_t *pixels, double seconds) {
            std::fill_n(pixels,272*340,0x17212b);
            draw_costume_preview(pixels,272,0,0,272,340,outfit,seconds,!unlocked);
        };
        if (extraCostumes) { box.add(1, "Previous"); box.add(2, "Next"); }
        if (unlocked && outfit != equipped) box.add(3, "Equip");
        box.add(0, "Close");
        const int choice = box.show();
        if (choice <= 0) return;
        if (choice == 3 && unlocked) {
            if (recomp_use_ashley_voice(outfit)) recomp_prepare_ashley_voice();
            equipped = outfit;
            save(L"Outfit", selected);
            game_audio_play_costume(outfit, *gameplay::guest<uint8_t>(TITLE_DATA(0x163c6f8)) / 255.f);
            return;
        }
        selected = (selected + (choice == 1 ? extraCostumes : 1)) % (extraCostumes + 1);
    }
}
const char *movieAudioOutput() { return audio.output.empty() ? nullptr : audio.output.c_str(); }

int recomp_frontend_click(float *x, float *y) {
    if (!xbox_FramebufferTakeClick(x, y)) return 0;
    *x = .5f + (*x - .5f) * std::max(1.f, recomp_frontend_aspect() * 9 / 16);
    return 1;
}
int recomp_window_mode() { return xbox_FramebufferWindowMode(); }
unsigned recomp_debug_frame_rate() {
    return rates[rateIndex] ? unsigned(rates[rateIndex]) : xbox_FramebufferDisplayRate();
}
unsigned recomp_subtitle_percent() { return subtitle; }
#if defined(__APPLE__)
bool host::pause_prompts() { return nativeMode == 3; }
#endif
int recomp_controller_prompts() { return controllerHints; }
int recomp_prompt_style() { return controllerStyle; }
int recomp_remap_icons_active() { return nativeMode >= 2 || !controllerHints; }
void recomp_native_menu_input(int active) { menu = active != 0; nativeMode = active; }
int recomp_teleport_count() { return teleport.count(); }
const char *recomp_choose_teleport(unsigned index) { return teleport.choose(index); }
int recomp_take_menu_shortcut(int screen) {
    if (shortcut == MENU_PAUSE_GROOVY && screen != 0x20) return 0;
    int result = shortcut;
    shortcut = 0;
    return result;
}

const char *recomp_button_name(unsigned index) {
    static constexpr const char *names[] = {"A","B","X","Y","Black","White","Left trigger","Right trigger",
        "Up","Down","Left","Right","Start","Back","Left click","Right click"};
    static constexpr const char *ps[] = {"Cross","Circle","Square","Triangle","R1","L1","L2","R2",
        "Up","Down","Left","Right","Options","Share","L3","R3"};
    if (index >= std::size(names)) return "";
    int style = recomp_prompt_style();
    if (index == 13 && style == PAD_DUALSENSE) return "Create";
    return style >= PAD_DS4 ? ps[index] : names[index];
}
unsigned recomp_bound_button(unsigned index) { return index < bindings.size() ? bindings[index] : 0; }
void recomp_bind_button(unsigned logical, unsigned physical) {
    if (logical >= bindings.size() || physical >= bindings.size()) return;
    std::swap(bindings[logical], *std::find(bindings.begin(), bindings.end(), physical));
    std::wstring map;
    for (unsigned button : bindings) map += L"0123456789ABCDEF"[button];
    host::write_setting(settings, L"Groovy", L"ButtonMap", map);
}
int recomp_vibration_preference(int original) { return vibration < 0 ? original : vibration; }
void recomp_confirm_vibration(int enabled) {
    vibration = enabled != 0;
    save(L"Vibration", vibration);
    if (!vibration) ed_rumble_set(0, 0);
}
unsigned recomp_settings_master_level() { return audio.level; }
void recomp_settings_audio_begin() { savedAudio = audio; }
void recomp_settings_audio_end(int cancel) {
    if (cancel) {
        if (savedAudio.output != audio.output) changeOutput(savedAudio.output);
        audio = savedAudio;
        applyAudio();
        return;
    }
    host::write_setting(settings, L"Groovy", L"AudioOutput", std::wstring(audio.output.begin(), audio.output.end()));
    save(L"AshleyVoice", audio.ashley);
    save(L"MasterLevel", audio.level);
    save(L"Muted", audio.muted);
    save(L"AudioAway", audio.away);
}

void recomp_settings_adjust(int section, int row, int direction) {
    auto cycle = [direction](int n, int count) { return (n + count + direction) % count; };
    auto toggle = [](int index) { applyGraphics(customProfile, index, !quality[index]); };
    if (section == SETTINGS_PAUSE && row == 0) {
        miniMap = !miniMap;
        save(L"MiniMap", miniMap);
    } else if (section == SETTINGS_AUDIO) {
        if (row == 0) audio.level = std::clamp(audio.level + 2 * direction, 0, 255);
        if (row == 3) audio.muted = !audio.muted;
        if (row == 4) cycleOutput(direction);
        if (row == AUDIO_ASHLEY_VOICE) {
            audio.ashley = !audio.ashley;
            if (recomp_use_ashley_voice(equipped.load())) recomp_prepare_ashley_voice();
        }
        if (row == 5) audio.away = !audio.away;
        applyAudio();
    } else if (section == SETTINGS_DISPLAY) {
        if (row == DISPLAY_FRAME_RATE) {
            constexpr int count = int(std::size(rates));
            rateIndex = (rateIndex + direction + count) % count;
            xbox_FramebufferSetRate(rates[rateIndex]);
            save(L"FrameRate", rates[rateIndex]);
        }
        if (row == DISPLAY_VSYNC) {
            const int enabled = !xbox_FramebufferVSync();
            if (xbox_FramebufferSetVSync(enabled)) save(L"VSync", enabled);
        }
        if (row == DISPLAY_WINDOW_MODE) {
            int mode = cycle(recomp_window_mode(), 3);
            xbox_FramebufferRequestWindowMode(mode);
            save(L"WindowMode", mode);
        }
        if (row == DISPLAY_PRESET) applyGraphics(cycle(profile, customProfile + 1));
        if (row == DISPLAY_RESOLUTION) {
            for (int i = 0; i < int(std::size(resolutions)); ++i) {
                if (int(resolutions[i].height) != quality[qualityHeight]) continue;
                applyGraphics(customProfile, qualityHeight, resolutions[cycle(i, std::size(resolutions))].height);
                break;
            }
        }
        if (row == DISPLAY_ANTIALIAS) toggle(qualityAA);
        if (row == DISPLAY_TEXTURE_FILTER) {
            auto it = std::find(textureFilterLevels.begin(), textureFilterLevels.end(), quality[qualityFilter].load());
            int index = cycle(int(it - textureFilterLevels.begin()), textureFilterLevels.size());
            applyGraphics(customProfile, qualityFilter, textureFilterLevels[index]);
        }
        if (row == DISPLAY_REFLECTIONS) toggle(qualityReflections);
        if (row == DISPLAY_FOV) {
            fovOffset = std::clamp(fovOffset + direction, minFovOffset, maxFovOffset);
            save(L"FovOffset", fovOffset);
        }
        if (row == DISPLAY_MOVIES) { fillMovies = !fillMovies; save(L"FillMovies", fillMovies); }
        if (row == DISPLAY_FOCUS) { runAway = !runAway; applyAudio(); save(L"RunAway", runAway); }
        if (row == DISPLAY_SUBTITLE_SCALE) {
            subtitle = std::clamp(int(subtitle) + 25 * direction, 75, 200);
            save(L"Subtitle", subtitle);
        }
    } else if (section == SETTINGS_APPEARANCE) {
        if (row == APPEARANCE_ART) toggle(qualityArt);
        if (row == APPEARANCE_LIGHTING) toggle(qualityLighting);
        if (row == APPEARANCE_COSTUMES) { showCostumes = !showCostumes; save(L"ShowCostumes", showCostumes); }
        if (row == APPEARANCE_SCALING) { smooth = !smooth; save(L"Smooth", smooth); }
        if (row == APPEARANCE_GAMMA) {
            gammaTenths = std::clamp(gammaTenths + direction, 8, 20);
            save(L"GammaTenths", gammaTenths);
        }
        if (row == APPEARANCE_CONTRAST) {
            contrast = std::clamp(contrast + 5 * direction, 80, 120);
            save(L"Contrast", contrast);
        }
        xbox_FramebufferSetPicture(smooth, gammaTenths, contrast);
    } else if (section == SETTINGS_REMAP) {
        if (row == REMAP_SPEED_X || row == REMAP_SPEED_Y) {
            int &speed = row == REMAP_SPEED_X ? cameraSpeedX : cameraSpeedY;
            speed = std::clamp(speed + 5 * direction, minCameraSpeed, maxCameraSpeed);
            save(row == REMAP_SPEED_X ? L"CameraSpeedX" : L"CameraSpeedY", speed);
            return;
        }
        if (row == REMAP_INVERT_X) invertX = !invertX;
        if (row == REMAP_INVERT_Y) invertY = !invertY;
        if (row == REMAP_STICK) swapSticks = !swapSticks;
        if (row == REMAP_PROMPTS) promptMode = cycle(promptMode, 3);
        if (row == REMAP_RESTORE) {
            promptMode = PROMPT_AUTO;
            invertX = invertY = true;
            cameraSpeedX = cameraSpeedY = 100;
            save(L"CameraSpeedX", cameraSpeedX);
            save(L"CameraSpeedY", cameraSpeedY);
            swapSticks = false;
            std::iota(bindings.begin(), bindings.end(), 0);
            recomp_bind_button(0, 0);
        }
        save(L"PromptMode", promptMode);
        save(L"InvertX", invertX);
        save(L"InvertY", invertY);
        save(L"SwapSticks", swapSticks);
    }
}

void recomp_settings_label(int section, int row, char *out, size_t size) {
    std::string formatted;
    const char *label = "";
    size = std::min<size_t>(size, 32);
    if (section == SETTINGS_GROOVY) {
        static constexpr const char *rows[] = {"Teleport", "Appearance"};
        static_assert(std::size(rows) == GROOVY_ROWS);
        if (unsigned(row) < std::size(rows)) label = rows[row];
    } else if (section == SETTINGS_TELEPORT) {
        if (unsigned(row) < unsigned(teleport.count())) label = gameplay::Teleport::labels[row];
    } else if (section == SETTINGS_APPEARANCE) {
        if (row == APPEARANCE_ART) label = recomp_enhanced_art() ? "AI + Upscaled Art   On" : "AI + Upscaled Art   Off";
        if (row == APPEARANCE_COSTUMES) label = showCostumes ? "Show Costumes   On" : "Show Costumes   Off";
        if (row == APPEARANCE_LIGHTING) label = recomp_enhanced_lighting() ? "Lighting   Enhanced" : "Lighting   Original";
        if (row == APPEARANCE_SCALING) label = smooth ? "Scaling   Smooth" : "Scaling   Sharp";
        if (row == APPEARANCE_GAMMA) {
            std::snprintf(out, size, "Gamma   %d.%d", gammaTenths / 10, gammaTenths % 10);
            return;
        }
        if (row == APPEARANCE_CONTRAST) {
            std::snprintf(out, size, "Contrast   %d.%02dx", contrast / 100, contrast % 100);
            return;
        }
    } else if (section == SETTINGS_AUDIO) {
        const char *rows[] = {"Master Volume", "FX Volume", "Music Volume", audio.muted ? "Mute   On" : "Mute   Off",
            "Output   System default", audio.away ? "Audio   Keep playing" : "Audio   Mute when away", audio.ashley ? "Ashley Voice   Ashley" : "Ashley Voice   Ash"};
        if (unsigned(row) < std::size(rows)) label = rows[row];
    } else if (section == SETTINGS_DISPLAY) {
        if (row == DISPLAY_PRESET) formatted = std::string("Graphics Preset   ") + (accelerated ? profileNames[profile] : "Software");
        if (row == DISPLAY_RESOLUTION) {
            for (auto r : resolutions) if (r.height == recomp_display_size().height)
                formatted = std::string("Resolution   ") + r.label;
        }
        if (row == DISPLAY_FOV) {
            if (!fovOffset) label = "Field of View   Original";
            else { std::snprintf(out, size, "Field of View   %+d deg", fovOffset); return; }
        }
        if (row == DISPLAY_ANTIALIAS) label = recomp_debug_antialias() ? "Anti-aliasing   FXAA" : "Anti-aliasing   Off";
        if (row == DISPLAY_TEXTURE_FILTER) {
            if (recomp_texture_filtering() == 1) label = "Texture Filtering   Original";
            else formatted = "Texture Filtering   " + std::to_string(recomp_texture_filtering()) + "x";
        }
        if (row == DISPLAY_REFLECTIONS) label = recomp_debug_reflections() ? "Reflections   On" : "Reflections   Off";
        if (row == DISPLAY_MOVIES) label = fillMovies ? "Movie Framing   Fill" : "Movie Framing   Fit";
        if (row == DISPLAY_FRAME_RATE && rates[rateIndex]) {
            std::snprintf(out, size, "Frame Rate   %d fps", rates[rateIndex]);
            return;
        }
        if (row == DISPLAY_FRAME_RATE) label = "Frame Rate   Match display";
        if (row == DISPLAY_VSYNC) label = xbox_FramebufferVSync() ? "VSync   On" : "VSync   Off";
        if (row == DISPLAY_WINDOW_MODE) label = recomp_window_mode() == 2 ? "Window   Fullscreen" :
            recomp_window_mode() == 1 ? "Window   Borderless" : "Window   Windowed";
        if (row == DISPLAY_FOCUS) label = runAway ? "Game   Keep running" : "Game   Pause when away";
        if (row == DISPLAY_SUBTITLE_SCALE) {
            static constexpr const char *sizes[]={"0.75x","1x","1.25x","1.5x","1.75x","2x"};
            std::snprintf(out, size, "Subtitle Scale   %s", sizes[(subtitle-75)/25]);
            return;
        }
    } else if (section == SETTINGS_REMAP) {
        if (row == REMAP_SPEED_X || row == REMAP_SPEED_Y) {
            const int speed = row == REMAP_SPEED_X ? cameraSpeedX : cameraSpeedY;
            std::snprintf(out, size, "Camera %c speed   %d.%02dx", row == REMAP_SPEED_X ? 'X' : 'Y',
                          speed / 100, speed % 100);
            return;
        }
        if (row == REMAP_INVERT_X) label = invertX ? "Invert X   On" : "Invert X   Off";
        if (row == REMAP_INVERT_Y) label = invertY ? "Invert Y   On" : "Invert Y   Off";
        if (row == REMAP_STICK) label = swapSticks ? "Movement   Right" : "Movement   Left";
        if (row == REMAP_PROMPTS) label = promptMode == PROMPT_AUTO ? "Prompts   Auto" :
            promptMode == PROMPT_PS ? "Prompts   PlayStation" : "Prompts   Xbox";
        if (row == REMAP_BUTTONS) label = "Button bindings";
        if (row == REMAP_RESTORE) label = "Restore original controls";
    } else if (section == SETTINGS_BINDINGS || section == SETTINGS_ASSIGN) label = recomp_button_name(row);
    else if (section == SETTINGS_PAUSE) {
        const char *rows[] = {miniMap ? "Mini Map   On" : "Mini Map   Off","Audio","Vibration","Controller","Display"};
        if (unsigned(row) < std::size(rows)) label = rows[row];
    }
    if (section == SETTINGS_AUDIO && row == 4 && !audio.output.empty()) {
        formatted = "Output   " + audio.output;
        for (char &c : formatted) if (c < 32 || c > 126 || c == '/' || c == '%') c = ' ';
    }
    std::snprintf(out, size, "%s", formatted.empty() ? label : formatted.c_str());
}
