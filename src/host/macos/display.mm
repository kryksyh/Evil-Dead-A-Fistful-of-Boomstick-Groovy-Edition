#import <AppKit/AppKit.h>
#include <SDL.h>
#include <SDL_syswm.h>

// SDL2 exposes the mode as an integer rate, sometimes zero on ProMotion.
// Ask the window's own screen for the exact period. On a variable-refresh
// screen this bounds the producer at the fastest interval of the active
// mode. The Metal swap chain still synchronizes to the actual display.
double mac_display_interval(SDL_Window *window) {
    @autoreleasepool {
        if (@available(macOS 12.0, *)) {
            SDL_SysWMinfo info{};
            SDL_VERSION(&info.version);
            if (SDL_GetWindowWMInfo(window, &info) && info.subsystem == SDL_SYSWM_COCOA) {
                NSScreen *screen = info.info.cocoa.window.screen;
                if (screen.minimumRefreshInterval > 0.) return screen.minimumRefreshInterval;
                if (screen.maximumFramesPerSecond > 0) return 1. / screen.maximumFramesPerSecond;
            }
        }
        return 0.;
    }
}
