#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <algorithm>
#include <array>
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
}

namespace {
host::Path settings;
uint64_t lastPlayable;
bool menu, swapSticks, invertX = true, invertY = true;
int vibration = -1;
unsigned subtitle = 100;
gameplay::Teleport teleport;
int shortcut;
uint64_t shortcutDeadline;
constexpr int rates[] = {0, 30, 60, 90, 120};
int rateIndex;
bool smooth;
int gammaTenths = 10, contrast = 100;
enum { SCALE_FILTER, GAMMA, CONTRAST, PICTURE_ROWS };
static_assert(int(PICTURE_ROWS) == int(APPEARANCE_ROWS));
std::array<unsigned, CONTROLLER_BUTTONS> bindings;
struct Audio {
    int level = 255;
    bool muted = false;
    bool away = true;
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

void applyAudio() {
    game_audio_volume(audio.level / 255.f, audio.muted);
    game_focus_policy(audio.away, runAway);
}

void motors(uint16_t left, uint16_t right) {
    XBOX_VIBRATION speeds{left, right};
    xbox_InputSetState(0, &speeds);
}

// Native dialogs run on the SDL event thread. Keep their data on the
// guest stack until the main thread returns the selection.
struct Dialog {
    const char *title;
    std::string text;
    std::array<SDL_MessageBoxButtonData, 4> buttons{};
    int count = 0;
    int choice = -1;

    void add(int id, const char *caption) { buttons[count++] = {0, id, caption}; }
    int show() {
        xbox_HostWindowCall([](void *context) {
            auto &box = *static_cast<Dialog *>(context);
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
};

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
    audio.level = preference(L"MasterLevel", 255, 0, 255);
    audio.muted = preference(L"Muted", 0, 0, 1);
    audio.away = preference(L"AudioAway", 1, 0, 1);
    runAway = preference(L"RunAway", 1, 0, 1);
    vibration = preference(L"Vibration", -1, 0, 1);
    subtitle = preference(L"Subtitle", 100, 75, 200);
    host_default("RECOMP_PRESENT_VSYNC", preference(L"VSync", 1, 0, 1) ? "1" : "0");
    int rate = preference(L"FrameRate", 0, 0, 120);
    if (const char *target = std::getenv("RECOMP_TARGET_FPS")) {
        char *end = nullptr;
        const long fps = std::strtol(target, &end, 10);
        if (end != target && !*end && fps >= 0 && fps <= 120) rate = int(fps);
    }
    auto found = std::find(std::begin(rates), std::end(rates), rate);
    rateIndex = found == std::end(rates) ? 0 : int(found - std::begin(rates));
    xbox_FramebufferSetRate(rates[rateIndex]);
    smooth = preference(L"Smooth", 0, 0, 1);
    gammaTenths = preference(L"GammaTenths", 10, 8, 20);
    contrast = preference(L"Contrast", 100, 80, 120);
    xbox_FramebufferSetPicture(smooth, gammaTenths, contrast);
    invertX = preference(L"InvertX", 1, 0, 1);
    invertY = preference(L"InvertY", 1, 0, 1);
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

void recomp_debug_open_codes() {
    Dialog box{"Cheat Codes", "The cheat magazine is unavailable in the SDL build."};
    box.add(0, "Close");
    box.show();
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
    lastPlayable = 0;
    teleport = {};
    shortcut = 0;
    achievements_level_begin();
    recomp_reset_camera_tilt();
}
float recomp_debug_level_step(float step) {
    uint32_t actor = gameplay::playerActor();
    gameplay::tickChallenges(actor, step, teleport.queued());
    if (teleport.waiting()) return step;
    gameplay::Teleport::Point position;
    if (teleport.position(actor, position)) {
        lastPlayable = xbox_HostNowNs();
        gameplay::sampleAchievements(actor);
        teleport.update(actor, position);
    } else lastPlayable = 0;
    return step;
}
int recomp_player_controls_active() {
    return lastPlayable && xbox_HostNowNs() - lastPlayable < 180000000ull &&
           !survival_reading() && gameplay::playerHasControl(gameplay::playerActor());
}
int recomp_player_view_visible() { return recomp_player_controls_active(); }
void recomp_camera_look(float *x, float *y) {
    if (gameplay::cinematicCameraActive()) return;
    if (!invertX) *x = -*x;
    if (!invertY) *y = -*y;
}

void recomp_debug_input(XBOX_INPUT_STATE *state) {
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

RecompDisplaySize recomp_display_size() { return {640, 480}; }
int recomp_frontend_widescreen() { return 0; }
float recomp_frontend_aspect() { return 4.f / 3.f; }
int recomp_window_mode() { return xbox_FramebufferWindowMode(); }
unsigned recomp_debug_frame_rate() {
    return rates[rateIndex] ? unsigned(rates[rateIndex]) : xbox_FramebufferDisplayRate();
}
unsigned recomp_subtitle_percent() { return subtitle; }
int recomp_controller_prompts() { return 1; }
int recomp_prompt_style() { return PAD_XBOX; }
int recomp_remap_icons_active() { return 0; }
void recomp_native_menu_input(int active) { menu = active != 0; }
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
    return index < std::size(names) ? names[index] : "";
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
    if (cancel) { audio = savedAudio; applyAudio(); return; }
    save(L"MasterLevel", audio.level);
    save(L"Muted", audio.muted);
    save(L"AudioAway", audio.away);
}

void recomp_settings_adjust(int section, int row, int direction) {
    if (section == SETTINGS_AUDIO) {
        if (row == 0) audio.level = std::clamp(audio.level + 2 * direction, 0, 255);
        if (row == 3) audio.muted = !audio.muted;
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
        if (row == DISPLAY_WINDOW_MODE) xbox_FramebufferRequestWindowMode(!recomp_window_mode());
        if (row == DISPLAY_FOCUS) { runAway = !runAway; applyAudio(); save(L"RunAway", runAway); }
        if (row == DISPLAY_SUBTITLE_SCALE) {
            subtitle = std::clamp(int(subtitle) + 25 * direction, 75, 200);
            save(L"Subtitle", subtitle);
        }
    } else if (section == SETTINGS_APPEARANCE) {
        if (row == SCALE_FILTER) { smooth = !smooth; save(L"Smooth", smooth); }
        if (row == GAMMA) {
            gammaTenths = std::clamp(gammaTenths + direction, 8, 20);
            save(L"GammaTenths", gammaTenths);
        }
        if (row == CONTRAST) {
            contrast = std::clamp(contrast + 5 * direction, 80, 120);
            save(L"Contrast", contrast);
        }
        xbox_FramebufferSetPicture(smooth, gammaTenths, contrast);
    } else if (section == SETTINGS_REMAP) {
        if (row == REMAP_INVERT_X) invertX = !invertX;
        if (row == REMAP_INVERT_Y) invertY = !invertY;
        if (row == REMAP_STICK) swapSticks = !swapSticks;
        if (row == REMAP_RESTORE) {
            invertX = invertY = true;
            swapSticks = false;
            std::iota(bindings.begin(), bindings.end(), 0);
            recomp_bind_button(0, 0);
        }
        save(L"InvertX", invertX);
        save(L"InvertY", invertY);
        save(L"SwapSticks", swapSticks);
    }
}

void recomp_settings_label(int section, int row, char *out, size_t size) {
    const char *label = "Unavailable";
    size = std::min<size_t>(size, 32);
    if (section == SETTINGS_GROOVY) {
        static constexpr const char *rows[] = {"Teleport", "Appearance"};
        static_assert(std::size(rows) == GROOVY_ROWS);
        if (unsigned(row) < std::size(rows)) label = rows[row];
    } else if (section == SETTINGS_TELEPORT) {
        if (unsigned(row) < unsigned(teleport.count())) label = gameplay::Teleport::labels[row];
    } else if (section == SETTINGS_APPEARANCE) {
        if (row == SCALE_FILTER) label = smooth ? "Scaling   Smooth" : "Scaling   Sharp";
        if (row == GAMMA) {
            std::snprintf(out, size, "Gamma   %d.%d", gammaTenths / 10, gammaTenths % 10);
            return;
        }
        if (row == CONTRAST) {
            std::snprintf(out, size, "Contrast   %d%%", contrast);
            return;
        }
    } else if (section == SETTINGS_AUDIO) {
        const char *rows[] = {"Master Volume", "FX Volume", "Music Volume", audio.muted ? "Mute   On" : "Mute   Off",
            "Output   System default", audio.away ? "Audio   Keep playing" : "Audio   Mute when away", "Voice   Original"};
        if (unsigned(row) < std::size(rows)) label = rows[row];
    } else if (section == SETTINGS_DISPLAY) {
        if (row == DISPLAY_FRAME_RATE && rates[rateIndex]) {
            std::snprintf(out, size, "Frame Rate   %d fps", rates[rateIndex]);
            return;
        }
        if (row == DISPLAY_FRAME_RATE) label = "Frame Rate   Match display";
        if (row == DISPLAY_VSYNC) label = xbox_FramebufferVSync() ? "VSync   On" : "VSync   Off";
        if (row == DISPLAY_WINDOW_MODE) label = recomp_window_mode() ? "Window   Borderless" : "Window   Windowed";
        if (row == DISPLAY_FOCUS) label = runAway ? "Game   Keep running" : "Game   Pause when away";
        if (row == DISPLAY_SUBTITLE_SCALE) {
            std::snprintf(out, std::min<size_t>(size, 32), "Subtitle scale   %u%%", subtitle);
            return;
        }
    } else if (section == SETTINGS_REMAP) {
        const char *rows[] = {invertX ? "Invert X   On" : "Invert X   Off", invertY ? "Invert Y   On" : "Invert Y   Off",
            swapSticks ? "Movement   Right" : "Movement   Left", "Prompts   Xbox", "Button bindings", "Restore original controls"};
        if (unsigned(row) < std::size(rows)) label = rows[row];
    } else if (section == SETTINGS_BINDINGS || section == SETTINGS_ASSIGN) label = recomp_button_name(row);
    else if (section == SETTINGS_PAUSE) {
        static constexpr const char *rows[] = {"Mini Map","Audio","Vibration","Controller","Display"};
        if (unsigned(row) < std::size(rows)) label = rows[row];
    }
    std::snprintf(out, std::min<size_t>(size, 32), "%s", label);
}
