/**
 * Show the guest framebuffer in a window: the POSIX half of fb_present.c.
 *
 * fb_present.c is Win32 GDI and runs its window on a thread of its own. That
 * cannot work on macOS, where AppKit -- and so SDL's video and event pump --
 * only runs on the process main thread, and the guest would otherwise own
 * that thread for the whole run. So the shape is inverted here:
 *
 *   process main thread   SDL window, the one SDL event loop, the presents
 *   "guest-main" pthread  the boot sequence and the recompiled entry point
 *
 * A title opts in by handing its boot sequence to xbox_HostWindowMain()
 * from main(). With RECOMP_FB_WINDOW set (the same switch as the Win32
 * window) it opens the window, starts the guest on a pthread with at least
 * the main thread's stack and, on macOS, its QoS, and pumps events and
 * presents until the guest returns or the window is closed. Without it, or
 * with RECOMP_HEADLESS=1, no display, or SDL video failing, the guest runs
 * on the calling thread exactly as before.
 *
 * Frames come from the executor's flip (xbox_FramebufferWindowPresent, on
 * the executor's thread). The flip copies the finished surface into a free
 * slot of three and publishes it with an index swap under a mutex held for a
 * few instructions, so the executor never waits for the window and the
 * window never reads guest memory the rasteriser may be writing. The surface
 * format is the GDI window's: 640x480 R5G6B5 or X8R8G8B8. An Xbox AA
 * surface may keep a double-width pitch with antialiasing disabled.
 * Before the first flip the window reads the AvSetDisplayMode
 * surface directly, as the GDI window does, for a title that never flips.
 *
 * Closing the window ends the process: the window owns the main thread, and
 * lifted code cannot be stopped mid-flight. atexit handlers still run.
 *
 * Knobs: RECOMP_PRESENT_VSYNC=0 turns off display synchronization;
 * RECOMP_WINDOW_SCALE=<n> sizes the window (default 2);
 * RECOMP_FULLSCREEN=1 starts in borderless desktop fullscreen.
 */
#if !defined(_WIN32)

#include <SDL.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

#include "video_player.h"
#include "platform/recomp_exit_hook.h"
#include "keyboard_sdl.h"     /* src/input: keys into the pad stand-in */
#include "xinput_xbox.h"

extern ptrdiff_t xbox_GetMemoryOffset(void);

#define FB_W 640u
#define FB_H 480u

/* ── Handoff: three slots, one each for writer, reader and the ready frame ── */

struct fb_slot {
    uint8_t *px, *host;
    size_t   cap;
    uint32_t bpp, width, height;
};

/* What the window takes from SDL, and gives back on every way out. */
#define FBWIN_SDL_SUBSYSTEMS \
    (SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER)

static struct fb_slot  s_slot[3];
static int             s_back = 0, s_ready = 1, s_front = 2;
static uint64_t        s_ready_seq;          /* frames published */
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int    s_running;            /* window up: flips copy */
static Uint32          s_frame_event;        /* wakes the main loop */
static volatile int    s_wake_pending;
static volatile int    s_in_present;         /* executor inside Present */
static volatile uint32_t s_fb_va, s_fb_pitch; /* AvSetDisplayMode surface */

/* Counted at the flip, read once a second for the title bar. */
static uint32_t s_frame_draws;
static unsigned s_rate;
static uint64_t s_display_ns;
static double (*s_refresh_query)(SDL_Window *);
static SDL_Renderer *s_renderer;
static int s_movie;
void xbox_FramebufferMovieVisible(int visible) { s_movie = visible; }
static unsigned s_extent, s_click;
static void (*s_overlay)(uint32_t *, int, int);
SDL_Renderer *xbox_FramebufferRenderer(void) { return s_renderer; }
void xbox_FramebufferSetOverlay(void (*draw)(uint32_t *, int, int)) { s_overlay = draw; }
unsigned xbox_FramebufferClientExtent(void) { return __atomic_load_n(&s_extent, __ATOMIC_RELAXED); }
int xbox_FramebufferTakeClick(float *x, float *y)
{
    unsigned hit = __atomic_exchange_n(&s_click, 0, __ATOMIC_RELAXED);
    if (!hit) return 0;
    *x = (hit & 65535) / 65535.f;
    *y = (hit >> 16) / 65535.f;
    return 1;
}
static int s_vsync;
static int s_smooth;
static unsigned s_picture = (10u << 8) | 100u;

void xbox_FramebufferSetRate(unsigned fps)
{
    __atomic_store_n(&s_rate, fps, __ATOMIC_RELAXED);
}

void xbox_FramebufferSetRefreshQuery(double (*query)(SDL_Window *))
{
    s_refresh_query = query;
}

/* Only SDL's main thread reads the window or its monitor. Check periodically
 * as well as on moves so an in-place display mode switch is picked up. */
static void refresh_display(SDL_Window *window)
{
    int width, height;
    SDL_GetWindowSize(window, &width, &height);
    __atomic_store_n(&s_extent, (unsigned)width | ((unsigned)height << 16), __ATOMIC_RELAXED);
    int display = SDL_GetWindowDisplayIndex(window);
    SDL_DisplayMode mode;
    double period = s_refresh_query ? s_refresh_query(window) : 0.;
    if (!(period >= 0.001 && period <= 0.1)) {
        if (display < 0 || SDL_GetCurrentDisplayMode(display, &mode) != 0 ||
            mode.refresh_rate < 10 || mode.refresh_rate > 1000)
            return;
        period = 1. / mode.refresh_rate;
    }
    uint64_t ns = (uint64_t)(period * 1e9 + .5);
    if (__atomic_exchange_n(&s_display_ns, ns, __ATOMIC_RELAXED) != ns)
        fprintf(stderr, "  [FBWIN] display %d refresh %.3f Hz\n", display, 1. / period);
}

unsigned xbox_FramebufferDisplayRate(void)
{
    uint64_t ns = __atomic_load_n(&s_display_ns, __ATOMIC_RELAXED);
    return ns ? (unsigned)((1000000000ull + ns / 2) / ns) : 0;
}

int xbox_FramebufferVSync(void)
{
    return __atomic_load_n(&s_vsync, __ATOMIC_RELAXED);
}

static void change_vsync(void *context)
{
#if SDL_VERSION_ATLEAST(2, 0, 18)
    int enabled = *(int *)context;
    if (SDL_RenderSetVSync(s_renderer, enabled) == 0)
        __atomic_store_n(&s_vsync, enabled, __ATOMIC_RELAXED);
    else
        fprintf(stderr, "  [FBWIN] Cannot change VSync: %s\n", SDL_GetError());
#else
    (void)context;
#endif
}

int xbox_FramebufferSetVSync(int enabled)
{
    return xbox_HostWindowCall(change_vsync, &enabled) && xbox_FramebufferVSync() == enabled;
}

void xbox_FramebufferSetPicture(int smooth, unsigned gamma_tenths, unsigned contrast_percent)
{
    __atomic_store_n(&s_smooth, smooth, __ATOMIC_RELAXED);
    __atomic_store_n(&s_picture, (gamma_tenths << 8) | contrast_percent, __ATOMIC_RELAXED);
}

/* SDL synchronizes presentation. The executor is a separate producer, so
 * bound its rate to the same display interval to avoid rendering throwaway
 * frames. Keep the fractional period (e.g. 59.94 Hz) throughout. */
static void pace(void)
{
    static uint64_t next, previous_step;
    unsigned rate = __atomic_load_n(&s_rate, __ATOMIC_RELAXED);
    uint64_t step = rate ? 1000000000ull / rate : __atomic_load_n(&s_display_ns, __ATOMIC_RELAXED);
    if (step != previous_step) {
        next = 0;
        previous_step = step;
    }
    if (!step) return;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
    if (now < next) {
        struct timespec delay = {0, (long)(next - now)};
        nanosleep(&delay, NULL);
    }
    if (now > next + step) next = now;
    next += step;
}

/* Only adjust the outgoing copy. Render-to-texture passes read the original. */
static void adjust_picture(uint8_t *data, size_t bytes)
{
    static unsigned last;
    static uint8_t lut[256];
    unsigned setting = __atomic_load_n(&s_picture, __ATOMIC_RELAXED);
    if (setting == ((10u << 8) | 100u)) return;
    if (last != setting) {
        double exponent = 10. / (setting >> 8);
        double contrast = (setting & 255) / 100.;
        for (unsigned i = 0; i < 256; ++i) {
            double x = (pow(i / 255., exponent) - .5) * contrast + .5;
            lut[i] = (uint8_t)(255. * fmin(1., fmax(0., x)) + .5);
        }
        last = setting;
    }
    for (size_t i = 0; i < bytes; i += 4) {
        data[i] = lut[data[i]];
        data[i+1] = lut[data[i+1]];
        data[i+2] = lut[data[i+2]];
    }
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
}

void xbox_FramebufferWindowSet(uint32_t fb_va, uint32_t pitch)
{
    s_fb_va = fb_va;
    if (pitch)
        s_fb_pitch = pitch;
}

/* These values are set and used on the executor thread. */
static uint32_t s_aa_y = 1;
static int s_disable_aa;
static float s_scale = 1.0f;

void xbox_FramebufferWindowSetAA(uint32_t sy)
{
    const char *disable = getenv("RECOMP_DISABLE_AA");
    const char *scale = getenv("RECOMP_RENDER_SCALE");
    s_disable_aa = disable && *disable && strcmp(disable, "0") != 0;
    s_aa_y = sy == 2 ? 2 : 1;
    s_scale = scale && *scale ? (float)atof(scale) : 1.0f;
    if (!(s_scale >= 0.25f && s_scale <= 1.0f))
        s_scale = 1.0f;
}

/* The window is opened by xbox_HostWindowMain, on the main thread. */
void xbox_FramebufferWindowStart(void) {}

/* The back slot is filled: make it the ready one. An unshown ready frame is
 * overwritten (dropped), never waited for. */
static void publish(uint32_t bpp)
{
    s_slot[s_back].bpp = bpp;          /* only this thread touches s_back */
    pthread_mutex_lock(&s_lock);
    {
        int t = s_ready;
        s_ready = s_back;
        s_back = t;
        s_ready_seq++;
    }
    pthread_mutex_unlock(&s_lock);

    /* Wake the main loop, once per batch of frames it has not looked at. */
    if (!__atomic_exchange_n(&s_wake_pending, 1, __ATOMIC_ACQ_REL)) {
        SDL_Event ev;
        memset(&ev, 0, sizeof ev);
        ev.type = s_frame_event;
        /* Not queued (full, or filtered): clear the latch, or no frame
         * would wake the loop again before its timeout. */
        if (SDL_PushEvent(&ev) <= 0)
            __atomic_store_n(&s_wake_pending, 0, __ATOMIC_RELEASE);
    }
}

unsigned xbox_FramebufferBackSlot(void) { return (unsigned)s_back; }

void xbox_FramebufferStageHostFrame(uint8_t *bgra, uint32_t width, uint32_t height)
{
    struct fb_slot *s = &s_slot[s_back];
    s->host = bgra;
    s->width = width;
    s->height = height;
}

static void finish_frame(struct fb_slot *s, uint32_t bpp)
{
    if (bpp == 4) {
        uint8_t *pixels = s->host ? s->host : s->px;
        adjust_picture(pixels, (size_t)s->width * s->height * bpp);
        if (s_overlay) s_overlay((uint32_t *)pixels, s->width, s->height);
    }
    pace();
    publish(bpp);
    s_slot[s_back].host = NULL;
}

static void present_copy(uint32_t fb_va, uint32_t pitch)
{
    struct fb_slot *s = &s_slot[s_back];
    const uint8_t *src;
    uint32_t bpp = pitch == FB_W * 8 ? 4 : pitch / FB_W, y;
    float sx = s_scale * (pitch == FB_W * 8 && !s_disable_aa ? 2 : 1);
    float sy = s_scale * s_aa_y;
    size_t need;

    if (s->host) {
        finish_frame(s, 4);
        return;
    }
    s->width = FB_W;
    s->height = FB_H;
    static uint32_t last_pitch;
    if (last_pitch != pitch) {
        fprintf(stderr, "  [FBWIN] surface 0x%08X pitch=%u bpp=%u sample=%.2fx%.2f\n",
                fb_va, pitch, bpp, sx, sy);
        last_pitch = pitch;
    }
    if (bpp != 2 && bpp != 4)
        return;
    need = (size_t)FB_W * FB_H * bpp;
    if (s->cap < need) {
        uint8_t *n = (uint8_t *)realloc(s->px, need);
        if (!n)
            return;
        s->px = n;
        s->cap = need;
    }
    src = (const uint8_t *)((uintptr_t)fb_va + xbox_GetMemoryOffset());
    for (y = 0; y < FB_H; y++) {
        uint8_t *dst = s->px + (size_t)y * FB_W * bpp;
        const uint8_t *row = src + (size_t)(y * sy) * pitch;
        if (sx == 1.0f)
            memcpy(dst, row, (size_t)FB_W * bpp);
        else
            for (uint32_t x = 0; x < FB_W; x++)
                memcpy(dst + x * bpp, row + (uint32_t)(x * sx) * bpp, bpp);
    }
    finish_frame(s, bpp);
}

/* Called by the pushbuffer executor when the title flips. */
void xbox_FramebufferWindowPresent(uint32_t fb_va, uint32_t pitch)
{
    /* Dekker-style handshake with the close path: each side stores its own
     * flag and then loads the other's, all seq_cst, so either the window sees
     * this present in flight or this present sees the window closing. */
    if (!__atomic_load_n(&s_running, __ATOMIC_SEQ_CST) || !fb_va || !pitch)
        return;
    __atomic_add_fetch(&s_in_present, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&s_running, __ATOMIC_SEQ_CST))
        present_copy(fb_va, pitch);
    __atomic_sub_fetch(&s_in_present, 1, __ATOMIC_SEQ_CST);
}

/* Title bar: "<XBE title> | FPS: n | draws: n", as the GDI window shows it.
 * Written by the loader and the flip, read once a second by the main
 * thread; a torn read shows one stale value for a second. */
static char s_title[128] = "Xbox Recomp";

void xbox_FramebufferWindowSetTitle(const uint16_t *name, int max_chars)
{
    char buf[sizeof s_title];
    size_t o = 0;
    int i;

    /* UTF-16 (the certificate's title) to UTF-8 for SDL. BMP only: a lone
     * surrogate becomes '?'. */
    for (i = 0; i < max_chars && name[i]; i++) {
        uint32_t c = name[i];
        if (c >= 0xD800 && c <= 0xDFFF)
            c = '?';
        if (c < 0x80) {
            if (o + 1 >= sizeof buf) break;
            buf[o++] = (char)c;
        } else if (c < 0x800) {
            if (o + 2 >= sizeof buf) break;
            buf[o++] = (char)(0xC0 | (c >> 6));
            buf[o++] = (char)(0x80 | (c & 0x3F));
        } else {
            if (o + 3 >= sizeof buf) break;
            buf[o++] = (char)(0xE0 | (c >> 12));
            buf[o++] = (char)(0x80 | ((c >> 6) & 0x3F));
            buf[o++] = (char)(0x80 | (c & 0x3F));
        }
    }
    if (o) {
        buf[o] = 0;
        memcpy(s_title, buf, o + 1);
    }
}

void xbox_FramebufferWindowFrameStats(uint32_t draws)
{
    __atomic_store_n(&s_frame_draws, draws, __ATOMIC_RELAXED);
}

/* ── The guest thread ─────────────────────────────────────────────────── */

static int (*s_guest_main)(void);
static volatile int s_guest_rc;
static Uint32 s_guest_done_event, s_call_event;

struct window_call {
    void (*callback)(void *);
    void *context;
    SDL_sem *done;
};

int xbox_HostWindowCall(void (*callback)(void *), void *context)
{
    if (!__atomic_load_n(&s_running, __ATOMIC_ACQUIRE))
        return 0;
    struct window_call call = {callback, context, SDL_CreateSemaphore(0)};
    if (!call.done)
        return 0;
    SDL_Event ev = {0};
    ev.type = s_call_event;
    ev.user.data1 = &call;
    int queued = SDL_PushEvent(&ev) > 0;
    if (queued)
        SDL_SemWait(call.done);
    SDL_DestroySemaphore(call.done);
    return queued;
}

static void *guest_thread(void *arg)
{
    SDL_Event ev;

    (void)arg;
    s_guest_rc = s_guest_main();
    memset(&ev, 0, sizeof ev);
    ev.type = s_guest_done_event;
    SDL_PushEvent(&ev);
    return NULL;
}

static int start_guest(void)
{
    pthread_attr_t attr;
    pthread_t th;
    struct rlimit rl;
    size_t stack = 64u << 20;
    int rc;

    /* At least the main thread's stack (8 MB by default), and generously
     * more: lifted code recurses on the native stack. */
    if (getrlimit(RLIMIT_STACK, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY
            && rl.rlim_cur > stack)
        stack = (size_t)rl.rlim_cur;

    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stack);
#if defined(__APPLE__)
    /* Same scheduling class as the thread it replaces, so moving the guest
     * off the main thread does not move it to the efficiency cores. */
    {
        qos_class_t qos;
        int rel;
        if (pthread_get_qos_class_np(pthread_self(), &qos, &rel) == 0
                && qos != QOS_CLASS_UNSPECIFIED)
            pthread_attr_set_qos_class_np(&attr, qos, rel);
    }
#endif
    rc = pthread_create(&th, &attr, guest_thread, NULL);
    pthread_attr_destroy(&attr);
    if (rc != 0)
        return 0;
    pthread_detach(th);
    return 1;
}

/* ── The window, on the process main thread ───────────────────────────── */

/* The guest requests changes. Only the process main thread touches the window. */
static SDL_atomic_t window_mode;
int xbox_FramebufferWindowMode(void) { return SDL_AtomicGet(&window_mode); }
void xbox_FramebufferRequestWindowMode(int mode) { SDL_AtomicSet(&window_mode, mode >= 0 && mode <= 2 ? mode : 0); }

static void (*focus_listener)(int);

void xbox_FramebufferSetFocusListener(void (*listener)(int))
{
    focus_listener = listener;
}

static int env_on(const char *name)
{
    const char *e = getenv(name);
    return e && *e && *e != '0';
}

int xbox_HostWindowMain(int (*guest_main)(void))
{
    SDL_Window *win;
    SDL_Renderer *ren;
    SDL_Texture *tex = NULL;
    uint32_t tex_bpp = 0, tex_width = 0, tex_height = 0;
    int tex_smooth = -1, movie_title = 0;
    uint64_t shown_seq = 0, t_title = 0, presented = 0, last_seq = 0;
    const int timing = env_on("RECOMP_DISPLAY_TIMING");
    const char *e;
    int vsync, scale, quit = 0, guest_done = 0, dirty = 1;

    /* Ctrl-C and SIGTERM keep their default meaning; SDL would turn them
     * into an SDL_QUIT that a headless run never reads. Set before the
     * headless return: audio and input start SDL subsystems there too. */
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    if (!env_on("RECOMP_FB_WINDOW") || env_on("RECOMP_HEADLESS"))
        return guest_main();

    e = getenv("RECOMP_PRESENT_VSYNC");
    vsync = !e || env_on("RECOMP_PRESENT_VSYNC");
    e = getenv("RECOMP_WINDOW_SCALE");
    scale = e ? atoi(e) : 2;
    if (scale < 1 || scale > 8)
        scale = 2;

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");
    if (SDL_Init(FBWIN_SDL_SUBSYSTEMS) != 0) {
        fprintf(stderr, "  [FBWIN] SDL video unavailable (%s); running headless\n",
                SDL_GetError());
        return guest_main();
    }
    /* Honor the same fullscreen environment setting as the Windows presenter. */
    Uint32 window_flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    int fullscreen = getenv("RECOMP_FULLSCREEN") ? env_on("RECOMP_FULLSCREEN") : xbox_FramebufferWindowMode();
    xbox_FramebufferRequestWindowMode(fullscreen);
    if (fullscreen)
        window_flags |= fullscreen == 2 ? SDL_WINDOW_FULLSCREEN : SDL_WINDOW_FULLSCREEN_DESKTOP;

    win = SDL_CreateWindow(s_title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                           (int)FB_W * scale, (int)FB_H * scale,
                           window_flags);
    ren = win ? SDL_CreateRenderer(win, -1,
                                   vsync ? SDL_RENDERER_PRESENTVSYNC : 0)
              : NULL;
    if (win && !ren && vsync) {
        fprintf(stderr, "  [FBWIN] VSync unavailable: %s\n", SDL_GetError());
        vsync = 0;
        ren = SDL_CreateRenderer(win, -1, 0);
    }
    if (!ren) {
        fprintf(stderr, "  [FBWIN] SDL window/renderer failed (%s); running headless\n",
                SDL_GetError());
        if (win)
            SDL_DestroyWindow(win);
        SDL_QuitSubSystem(FBWIN_SDL_SUBSYSTEMS);
        return guest_main();
    }
    SDL_RenderSetLogicalSize(ren, (int)FB_W, (int)FB_H);
    s_renderer = ren;
    __atomic_store_n(&s_vsync, vsync, __ATOMIC_RELAXED);
    refresh_display(win);
    {
        SDL_RendererInfo ri;
        if (SDL_GetRendererInfo(ren, &ri) == 0)
            fprintf(stderr, "  [FBWIN] framebuffer window open (%ux%u, SDL %s renderer,"
                    " vsync %s); guest runs on a pthread\n",
                    FB_W, FB_H, ri.name, vsync ? "on" : "off");
    }

    s_guest_done_event = SDL_RegisterEvents(3);
    if (s_guest_done_event == (Uint32)-1) {
        fprintf(stderr, "  [FBWIN] SDL_RegisterEvents failed; running headless\n");
        SDL_DestroyRenderer(ren);
        SDL_DestroyWindow(win);
        SDL_QuitSubSystem(FBWIN_SDL_SUBSYSTEMS);
        return guest_main();
    }
    s_frame_event = s_guest_done_event + 1;
    s_call_event = s_guest_done_event + 2;
    s_guest_main = guest_main;
    /* This thread pumps SDL events from here on, which also updates the
     * game controllers; the input layer then only reads them. */
    xbox_InputSetMainPump(1);
    xbox_InputSdlInit();
    s_running = 1;
    if (!start_guest()) {
        fprintf(stderr, "  [FBWIN] cannot start the guest thread; running headless\n");
        s_running = 0;
        xbox_InputSetMainPump(0);
        SDL_DestroyRenderer(ren);
        SDL_DestroyWindow(win);
        SDL_QuitSubSystem(FBWIN_SDL_SUBSYSTEMS);
        return guest_main();
    }

    t_title = now_ms();
    while (!quit && !guest_done) {
        SDL_Event ev;
        uint64_t seq, now;
        const uint8_t *px = NULL;
        uint32_t bpp = 0, pitch = 0, width = FB_W, height = FB_H;

        /* Before the first flip, poll at the display rate: the window then
         * reads the display surface itself. After, the flip's event wakes
         * the loop. */
        if (SDL_WaitEventTimeout(&ev, shown_seq ? 100 : 16)) {
            do {
                /* Keys for the pad stand-in, and the window events that
                 * release them; it only reads the event. */
                xbox_InputSdlEvent(&ev);
                if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.button == SDL_BUTTON_LEFT) {
                    int w, h;
                    SDL_RenderGetLogicalSize(ren, &w, &h);
                    if (w && h && ev.button.x >= 0 && ev.button.y >= 0 && ev.button.x < w && ev.button.y < h) {
                        unsigned x = ev.button.x * 65535u / w, y = ev.button.y * 65535u / h;
                        __atomic_store_n(&s_click, x | (y << 16), __ATOMIC_RELAXED);
                    }
                }
                if (ev.type == SDL_WINDOWEVENT &&
                    (ev.window.event == SDL_WINDOWEVENT_MOVED ||
#if SDL_VERSION_ATLEAST(2, 0, 18)
                     ev.window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED ||
#endif
                     ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED))
                    refresh_display(win);
                if (focus_listener && ev.type == SDL_WINDOWEVENT) {
                    if (ev.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) focus_listener(1);
                    if (ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST) focus_listener(0);
                }
                if (ev.type == SDL_QUIT)
                    quit = 1;
                else if (ev.type == s_call_event) {
                    struct window_call *call = ev.user.data1;
                    uint64_t entered = now_ms();
                    call->callback(call->context);
                    SDL_SemPost(call->done);
                    /* Exclude waits in modal native panels from the frame counter. */
                    if (now_ms() - entered > 100) {
                        t_title = now_ms();
                        presented = 0;
                        last_seq = shown_seq;
                    }
                }
                else if (ev.type == s_guest_done_event)
                    guest_done = 1;
                else if (ev.type == s_frame_event)
                    __atomic_store_n(&s_wake_pending, 0, __ATOMIC_RELEASE);
                else if (ev.type == SDL_WINDOWEVENT
                         && (ev.window.event == SDL_WINDOWEVENT_EXPOSED
                             || ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED))
                    dirty = 1;
            } while (SDL_PollEvent(&ev));
        }

        if (s_movie) {
            if (!movie_title) SDL_SetWindowTitle(win, s_title);
            movie_title = 1;
            continue;
        }
        if (movie_title) {
            movie_title = 0;
            t_title = now_ms();
            presented = 0;
            last_seq = shown_seq;
        }
        int requested = xbox_FramebufferWindowMode();
        if (requested != fullscreen) {
            if (SDL_SetWindowFullscreen(win, requested == 2 ? SDL_WINDOW_FULLSCREEN : requested ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0) == 0)
                fullscreen = requested;
            else
                xbox_FramebufferRequestWindowMode(fullscreen);
            dirty = 1;
        }
        pthread_mutex_lock(&s_lock);
        seq = s_ready_seq;
        if (seq != shown_seq) {
            int t = s_front;
            s_front = s_ready;
            s_ready = t;
        }
        pthread_mutex_unlock(&s_lock);

        if (seq != shown_seq) {
            shown_seq = seq;
            px = s_slot[s_front].host ? s_slot[s_front].host : s_slot[s_front].px;
            bpp = s_slot[s_front].bpp;
            width = s_slot[s_front].width;
            height = s_slot[s_front].height;
            pitch = width * bpp;
        } else if (!shown_seq && s_fb_va && s_fb_pitch) {
            /* No flip yet: the display surface, as the GDI window reads it. */
            bpp = s_fb_pitch / FB_W;
            pitch = s_fb_pitch;
            if (bpp == 2 || bpp == 4)
                px = (const uint8_t *)((uintptr_t)s_fb_va + xbox_GetMemoryOffset());
        }
        if (px) {
            if (!tex || bpp != tex_bpp || width != tex_width || height != tex_height) {
                if (timing) fprintf(stderr, "  [FBWIN] presenting %ux%u\n", width, height);
                tex_width = width;
                tex_height = height;
                SDL_RenderSetLogicalSize(ren, width, height);
                if (tex)
                    SDL_DestroyTexture(tex);
                tex = SDL_CreateTexture(ren, bpp == 4 ? SDL_PIXELFORMAT_BGRA32
                                                      : SDL_PIXELFORMAT_RGB565,
                                        SDL_TEXTUREACCESS_STREAMING,
                                        (int)width, (int)height);
                if (tex) SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_NONE);
                tex_bpp = bpp;
                tex_smooth = -1;
            }
#if SDL_VERSION_ATLEAST(2, 0, 12)
            int smooth = __atomic_load_n(&s_smooth, __ATOMIC_RELAXED);
            if (tex && smooth != tex_smooth) {
                SDL_SetTextureScaleMode(tex, smooth ? SDL_ScaleModeLinear : SDL_ScaleModeNearest);
                tex_smooth = smooth;
            }
#endif
            if (tex)
                SDL_UpdateTexture(tex, NULL, px, (int)pitch);
            dirty = 1;
        }
        if (dirty) {
            dirty = 0;
            SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
            SDL_RenderClear(ren);
            if (tex)
                SDL_RenderCopy(ren, tex, NULL, NULL);
            SDL_RenderPresent(ren);
            if (px && shown_seq) ++presented;
        }

        now = now_ms();
        if (now - t_title >= 1000) {
            refresh_display(win);
            char tb[192];
            snprintf(tb, sizeof tb, "%s | FPS: %.1f | draws: %u", s_title,
                     (double)presented * 1000.0 / (double)(now - t_title),
                     (unsigned)__atomic_load_n(&s_frame_draws, __ATOMIC_RELAXED));
            SDL_SetWindowTitle(win, tb);
            if (timing)
                fprintf(stderr, "  [FBWIN] %llu ms: %llu submitted, %llu presented\n",
                        (unsigned long long)(now - t_title), (unsigned long long)(shown_seq - last_seq),
                        (unsigned long long)presented);
            last_seq = shown_seq;
            t_title = now;
            presented = 0;
        }
    }

    /* No present may be mid-publish (it pushes an SDL event) once SDL goes. */
    __atomic_store_n(&s_running, 0, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&s_in_present, __ATOMIC_SEQ_CST))
        sched_yield();
    fprintf(stderr, "  [FBWIN] %s\n", quit ? "window closed" : "guest returned");
    fflush(stdout);
    fflush(stderr);

    /* Only release this window's subsystems. The audio and input threads
     * can still be using their SDL devices until process exit. */
    if (quit)
        recomp_exit_hook_run("window");
    if (tex)
        SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_QuitSubSystem(FBWIN_SDL_SUBSYSTEMS);
    if (quit) {
        /* Guest worker threads are still live. Running static destructors
         * here races the executor's texture and pipeline caches. Required
         * host cleanup already ran through recomp_exit_hook_run above. */
        fflush(NULL);
        _Exit(0);
    }
    return s_guest_rc;
}

#endif /* !_WIN32 */
