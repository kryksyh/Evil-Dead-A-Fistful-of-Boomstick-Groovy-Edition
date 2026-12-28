#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <csignal>
#include <cstdio>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <string>
#include "host/host.h"
#include "debug_menu.h"
#include "xbox_memory_layout.h"
#include "xinput_xbox.h"
extern "C" {
#include "video_player.h"
}

namespace fs = std::filesystem;
#if defined(__APPLE__)
bool start_metal_renderer();
double mac_display_interval(SDL_Window *);
#endif
namespace {
fs::path profile;

void fault(int number, siginfo_t *info, void *context) {
    const int saved_errno = errno;
    // Only resume instructions which the runtime decoded as hardware accesses.
    if (xbox_PosixMmioFault(context, reinterpret_cast<uintptr_t>(info->si_addr))) {
        errno = saved_errno;
        return;
    }
    std::signal(number, SIG_DFL);
    std::raise(number);
}

bool select_install(const char *root) {
    if (root) {
        fs::current_path(root);
    } else {
        char *base = SDL_GetBasePath();
        fs::path dir = base ? base : ".";
        SDL_free(base);
        for (int i = 0; i < 8; ++i, dir = dir.parent_path()) {
            if (fs::is_regular_file(dir / "game/Default.xbe") || fs::exists(dir / "Setup.cmd")) {
                fs::current_path(dir);
                break;
            }
        }
    }
    return fs::is_regular_file("game/Default.xbe") && !fs::exists(".setup-incomplete");
}

bool prepare_profile() {
    const char *override_dir = std::getenv("RECOMP_SAVE_DIR");
    if (override_dir && *override_dir) {
        profile = fs::absolute(override_dir);
    } else {
        char *path = SDL_GetPrefPath("xboxrecomp", "Boomstick");
        if (!path) return false;
        profile = path;
        SDL_free(path);
    }
    // The runtime reserves 96 bytes of MAX_PATH for guest names.
    if (profile.native().size() > MAX_PATH - 96) return false;
    fs::create_directories(profile);
    return setenv("RECOMP_SAVE_DIR", profile.c_str(), 1) == 0;
}

int guest_main() {
    xbox_InputInit();
    return boomstick_run(profile.c_str());
}
}

void host_default(const char *key, const char *value) { setenv(key, value, 0); }
void host_error(const char *message) { std::fprintf(stderr, "[BOOT] %s\n", message); }
int host_pad_connected() { return xbox_InputIsConnected(0); }

int main(int argc, char **argv) try {
    SDL_SetMainReady();
    if (argc > 2 || !select_install(argc == 2 ? argv[1] : nullptr)) {
        host_error("Run tools/release/setup_game.py first. Optional argument: prepared project directory.");
        return 1;
    }
    if (!prepare_profile()) {
        host_error("Cannot prepare the save directory. Set RECOMP_SAVE_DIR to a short writable path.");
        return 1;
    }
    boomstick_defaults();
#if defined(__APPLE__)
    xbox_FramebufferSetRefreshQuery(mac_display_interval);
    const char *software = std::getenv("RECOMP_SOFTWARE_RENDERER");
    const bool metal = (!software || !*software || *software == '0') && start_metal_renderer();
    if (!metal) setenv("RECOMP_SOFTWARE_RENDERER", "1", 1);
    recomp_debug_enable_video(metal);
#else
    host_default("RECOMP_SOFTWARE_RENDERER", "1");
#endif
    struct sigaction action{};
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_SIGINFO;
    action.sa_sigaction = fault;
    if (sigaction(SIGSEGV, &action, nullptr) || sigaction(SIGBUS, &action, nullptr)) {
        std::perror("Installing Xbox device handlers");
        return 1;
    }
    const auto directory = profile.u32string();
    const std::wstring wide(directory.begin(), directory.end());
    recomp_debug_init(wide.c_str());
    // AppKit requires the SDL event pump on the process main thread.
    return xbox_HostWindowMain(guest_main);
} catch (const std::exception &error) {
    host_error(error.what());
    return 1;
}
