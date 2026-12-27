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
 * format is the GDI window's: 640x480, bpp from pitch / 640, 2 = R5G6B5,
 * 4 = X8R8G8B8. Before the first flip the window reads the AvSetDisplayMode
 * surface directly, as the GDI window does, for a title that never flips.
 *
 * Closing the window ends the process: the window owns the main thread, and
 * lifted code cannot be stopped mid-flight. atexit handlers still run.
 *
 * Knobs: RECOMP_PRESENT_VSYNC=0 presents without waiting for the display;
 * RECOMP_WINDOW_SCALE=<n> sizes the window (default 2);
 * RECOMP_FULLSCREEN=1 starts in borderless desktop fullscreen.
 */
#if !defined(_WIN32)

#include <SDL.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

#include "video_player.h"
#include "pvideo_scanout.h"
#include "../nv2a/nv2a_mmio_hook.h"
#include "keyboard_sdl.h"     /* src/input: keys into the pad stand-in */
#include "xinput_xbox.h"

extern ptrdiff_t xbox_GetMemoryOffset(void);

#define FB_W 640u
#define FB_H 480u

/* ── Handoff: three slots, one each for writer, reader and the ready frame ── */

struct fb_slot {
    uint8_t *px;
    size_t   cap;
    uint32_t w;
    uint32_t h;
    uint32_t bpp;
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
static volatile uint32_t s_aa_sy = 1;         /* 2 for 2x2 FSAA (1280x960) */

/* Counted at the flip, read once a second for the title bar. */
static uint64_t s_flips;
static uint32_t s_frame_draws;

/* Last PVIDEO YUY2 overlay frame (kept after bank consume, matching Win32). */
static uint8_t  *s_pvideo_source;
static size_t    s_pvideo_bytes;
static unsigned  s_pvideo_bank;
static uint32_t  s_pvideo_regs[0x1000 / 4];

/* Composite any active NV2A PVIDEO YUY2 video overlay onto a 32-bit XRGB
 * presentation buffer (converting 16-bit R5G6B5 when needed). Returns a
 * pointer to the composited buffer (and sets *out_pitch, *out_bpp = 4) when
 * an overlay was drawn, or NULL if no PVIDEO overlay is active. */
static const uint8_t *sdl_apply_pvideo(const uint8_t *px, uint32_t w, uint32_t h,
                                       uint32_t bpp, uint32_t pitch,
                                       uint32_t **scratch, size_t *scratch_cap,
                                       uint32_t *out_pitch, uint32_t *out_bpp)
{
    uint32_t regs[0x1000 / 4];
    unsigned bank;
    int presented = 0;
    int active = 0;

    if (!nv2a_hook_pvideo_snapshot(regs))
        return NULL;
    if ((regs[NV_PVIDEO_STOP / 4] & 1u) ||
        (s_pvideo_source &&
         regs[(NV_PVIDEO_SIZE_IN + s_pvideo_bank * 4) / 4] == UINT32_MAX)) {
        free(s_pvideo_source);
        s_pvideo_source = NULL;
        if (regs[NV_PVIDEO_STOP / 4] & 1u)
            return NULL;
    }

    for (bank = 0; bank < 2; ++bank) {
        if (regs[NV_PVIDEO_BUFFER / 4] & (1u << (bank * 4u))) {
            active = 1;
            break;
        }
    }
    if (!active && !s_pvideo_source)
        return NULL;

    {
        size_t need = (size_t)w * (size_t)h * sizeof(uint32_t);
        uint32_t y, x;
        if (*scratch_cap < need) {
            uint32_t *nb = (uint32_t *)realloc(*scratch, need);
            if (!nb)
                return NULL;
            *scratch = nb;
            *scratch_cap = need;
        }
        if (bpp == 4) {
            for (y = 0; y < h; y++)
                memcpy(*scratch + (size_t)y * w, px + (size_t)y * pitch, (size_t)w * 4u);
        } else {
            for (y = 0; y < h; y++) {
                const uint16_t *row = (const uint16_t *)(px + (size_t)y * pitch);
                uint32_t *dst = *scratch + (size_t)y * w;
                for (x = 0; x < w; x++) {
                    uint16_t p = row[x];
                    uint32_t r = ((uint32_t)((p >> 11) & 0x1Fu) * 255u) / 31u;
                    uint32_t g = ((uint32_t)((p >>  5) & 0x3Fu) * 255u) / 63u;
                    uint32_t b = ((uint32_t)( p        & 0x1Fu) * 255u) / 31u;
                    dst[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
                }
            }
        }
    }

    for (bank = 0; bank < 2; ++bank) {
        uint64_t physical = (uint64_t)regs[(NV_PVIDEO_BASE + bank * 4) / 4] +
                            regs[(NV_PVIDEO_OFFSET + bank * 4) / 4];
        unsigned pv_pitch = regs[(NV_PVIDEO_FORMAT + bank * 4) / 4] & NV_PVIDEO_FORMAT_PITCH;
        unsigned pv_h = (regs[(NV_PVIDEO_SIZE_IN + bank * 4) / 4] >> 16) & 0x7ff;
        uint64_t bytes = (uint64_t)pv_pitch * pv_h;
        uint8_t *snapshot;

        if (!(regs[NV_PVIDEO_BUFFER / 4] & (1u << (bank * 4u)))) continue;
        if (!bytes || physical + bytes > 0x04000000u) continue;
        snapshot = (uint8_t *)malloc((size_t)bytes);
        if (!snapshot) continue;
        memcpy(snapshot,
               (const void *)((uintptr_t)(0x80000000u + (uint32_t)physical) +
                              (uintptr_t)xbox_GetMemoryOffset()),
               (size_t)bytes);
        if (!pvideo_scanout(regs, snapshot, (size_t)bytes, *scratch, w, h, bank)) {
            free(snapshot);
            continue;
        }
        free(s_pvideo_source);
        s_pvideo_source = snapshot;
        s_pvideo_bytes = (size_t)bytes;
        s_pvideo_bank = bank;
        memcpy(s_pvideo_regs, regs, sizeof(s_pvideo_regs));
        presented = 1;
        nv2a_hook_pvideo_consume(bank);
    }
    if (!presented && s_pvideo_source) {
        if (pvideo_scanout(s_pvideo_regs, s_pvideo_source, s_pvideo_bytes,
                           *scratch, w, h, s_pvideo_bank))
            presented = 1;
    }
    if (!presented)
        return NULL;
    *out_pitch = w * 4u;
    *out_bpp = 4u;
    return (const uint8_t *)(*scratch);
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

void xbox_FramebufferWindowSetAA(uint32_t sy)
{
    s_aa_sy = (sy >= 2u) ? 2u : 1u;
}

/* The window is opened by xbox_HostWindowMain, on the main thread. */
void xbox_FramebufferWindowStart(void) {}

/* The back slot is filled: make it the ready one. An unshown ready frame is
 * overwritten (dropped), never waited for. */
static void publish(uint32_t w, uint32_t h, uint32_t bpp)
{
    s_slot[s_back].w   = w;            /* only this thread touches s_back */
    s_slot[s_back].h   = h;
    s_slot[s_back].bpp = bpp;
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

static void present_copy(uint32_t fb_va, uint32_t pitch)
{
    struct fb_slot *s = &s_slot[s_back];
    const uint8_t *src;
    uint32_t w = FB_W, h = FB_H, bpp, y;
    size_t need;

    if (pitch >= FB_W * 8u && (s_aa_sy >= 2u || pitch == 5120u)) {
        w = FB_W * 2u;
        h = FB_H * 2u;
    }
    bpp = pitch / w;
    if (bpp != 2 && bpp != 4)
        return;
    need = (size_t)w * h * bpp;
    if (s->cap < need) {
        uint8_t *n = (uint8_t *)realloc(s->px, need);
        if (!n)
            return;
        s->px = n;
        s->cap = need;
    }
    src = (const uint8_t *)((uintptr_t)fb_va + xbox_GetMemoryOffset());
    for (y = 0; y < h; y++)
        memcpy(s->px + (size_t)y * w * bpp, src + (size_t)y * pitch,
               (size_t)w * bpp);
    publish(w, h, bpp);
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
    __atomic_add_fetch(&s_flips, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&s_frame_draws, draws, __ATOMIC_RELAXED);
}

/* ── The guest thread ─────────────────────────────────────────────────── */

static int (*s_guest_main)(void);
static volatile int s_guest_rc;
static Uint32 s_guest_done_event;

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

static int env_on(const char *name)
{
    const char *e = getenv(name);
    return e && *e && *e != '0';
}

/* Generate an emerald Plumbob 32x32 RGBA window icon so Linux/macOS panels,
 * docks, and Alt-Tab switchers show the Sims icon without external files. */
static void set_plumbob_window_icon(SDL_Window *win)
{
    uint32_t px[32 * 32];
    int y, x;
    SDL_Surface *surf;

    if (!win) return;
    memset(px, 0, sizeof(px));
    for (y = 0; y < 32; y++) {
        float ny = ((float)y + 0.5f - 16.0f) / 14.5f;
        float ay = ny < 0.0f ? -ny : ny;
        float half_w = (1.0f - ay) * 0.62f;
        if (half_w <= 0.0f) continue;
        for (x = 0; x < 32; x++) {
            float nx = ((float)x + 0.5f - 16.0f) / 14.5f;
            float ax = nx < 0.0f ? -nx : nx;
            if (ax <= half_w) {
                /* 4-facet emerald shading matching assets/plumbob.ico */
                uint8_t r, g, b;
                if (ax > half_w - 0.08f) {
                    r = 12; g = 92; b = 36;
                } else if (ny < 0.0f && nx < 0.0f) {
                    r = 140; g = 255; b = 152;
                } else if (ny < 0.0f) {
                    r = 56; g = 224; b = 88;
                } else if (nx < 0.0f) {
                    r = 34; g = 188; b = 64;
                } else {
                    r = 18; g = 132; b = 46;
                }
                px[y * 32 + x] = ((uint32_t)255u << 24)
                               | ((uint32_t)r << 16)
                               | ((uint32_t)g << 8)
                               | (uint32_t)b;
            }
        }
    }
    surf = SDL_CreateRGBSurfaceFrom(px, 32, 32, 32, 32 * 4,
                                    0x00FF0000u, 0x0000FF00u,
                                    0x000000FFu, 0xFF000000u);
    if (surf) {
        SDL_SetWindowIcon(win, surf);
        SDL_FreeSurface(surf);
    }
}

int xbox_HostWindowMain(int (*guest_main)(void))
{
    SDL_Window *win;
    SDL_Renderer *ren;
    SDL_Texture *tex = NULL;
    uint32_t *pvideo_scratch = NULL;
    size_t pvideo_scratch_cap = 0;
    uint32_t tex_w = 0, tex_h = 0, tex_bpp = 0;
    uint64_t shown_seq = 0, t_title = 0, flips_title = 0;
    const char *e;
    int vsync, stretch, show_fps, scale, win_w, win_h;
    int is_fs = 0, quit = 0, guest_done = 0, dirty = 1;

    /* Ctrl-C and SIGTERM keep their default meaning; SDL would turn them
     * into an SDL_QUIT that a headless run never reads. Set before the
     * headless return: audio and input start SDL subsystems there too. */
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    if (!env_on("RECOMP_FB_WINDOW") || env_on("RECOMP_HEADLESS"))
        return guest_main();

    e = getenv("RECOMP_PRESENT_VSYNC");
    if (!e || !*e)
        e = getenv("RECOMP_VSYNC");
    vsync = !e || (*e != '0');
    stretch = env_on("RECOMP_ASPECT_STRETCH");
    show_fps = env_on("RECOMP_SHOW_FPS");
    e = getenv("RECOMP_WINDOW_SCALE");
    scale = e ? atoi(e) : 2;
    if (scale < 1 || scale > 8)
        scale = 2;
    win_w = (int)FB_W * scale;
    win_h = (int)FB_H * scale;
    {
        const char *ww = getenv("RECOMP_WINDOW_WIDTH");
        const char *wh = getenv("RECOMP_WINDOW_HEIGHT");
        if (ww && wh) {
            int nw = atoi(ww), nh = atoi(wh);
            if (nw >= 320 && nw <= 7680 && nh >= 240 && nh <= 4320) {
                win_w = nw;
                win_h = nh;
            }
        }
    }

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "0");
    if (SDL_Init(FBWIN_SDL_SUBSYSTEMS) != 0) {
        fprintf(stderr, "  [FBWIN] SDL video unavailable (%s); running headless\n",
                SDL_GetError());
        return guest_main();
    }
    SDL_DisableScreenSaver();
    /* Honor the same fullscreen environment setting as the Windows presenter. */
    Uint32 window_flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    if (env_on("RECOMP_FULLSCREEN")) {
        window_flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
        is_fs = 1;
    }

    win = SDL_CreateWindow(s_title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                           win_w, win_h, window_flags);
    if (win) {
        set_plumbob_window_icon(win);
        if (is_fs)
            SDL_ShowCursor(SDL_DISABLE);
    }
    ren = win ? SDL_CreateRenderer(win, -1,
                                   vsync ? SDL_RENDERER_PRESENTVSYNC : 0)
              : NULL;
    if (!ren) {
        fprintf(stderr, "  [FBWIN] SDL window/renderer failed (%s); running headless\n",
                SDL_GetError());
        if (win)
            SDL_DestroyWindow(win);
        SDL_QuitSubSystem(FBWIN_SDL_SUBSYSTEMS);
        return guest_main();
    }
    if (!stretch)
        SDL_RenderSetLogicalSize(ren, (int)FB_W, (int)FB_H);
    {
        SDL_RendererInfo ri;
        if (SDL_GetRendererInfo(ren, &ri) == 0)
            fprintf(stderr, "  [FBWIN] framebuffer window open (%dx%d, SDL %s renderer,"
                    " vsync %s, aspect %s); guest runs on a pthread\n",
                    win_w, win_h, ri.name, vsync ? "on" : "off",
                    stretch ? "stretch" : "4:3");
    }

    s_guest_done_event = SDL_RegisterEvents(2);
    if (s_guest_done_event == (Uint32)-1) {
        fprintf(stderr, "  [FBWIN] SDL_RegisterEvents failed; running headless\n");
        SDL_DestroyRenderer(ren);
        SDL_DestroyWindow(win);
        SDL_QuitSubSystem(FBWIN_SDL_SUBSYSTEMS);
        return guest_main();
    }
    s_frame_event = s_guest_done_event + 1;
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

    while (!quit && !guest_done) {
        SDL_Event ev;
        uint64_t seq, now;
        const uint8_t *px = NULL;
        uint32_t w = FB_W, h = FB_H, bpp = 0, pitch = 0;

        /* Before the first flip, poll at the display rate: the window then
         * reads the display surface itself. After, the flip's event wakes
         * the loop. */
        if (SDL_WaitEventTimeout(&ev, shown_seq ? 100 : 16)) {
            do {
                /* Intercept host window hotkeys BEFORE forwarding to guest pad,
                 * so Alt+Enter doesn't trigger Start and F2/F11/Cmd+Q stay host-only. */
#if defined(__APPLE__)
                if (ev.type == SDL_KEYDOWN && !ev.key.repeat
                    && (ev.key.keysym.mod & KMOD_GUI)
                    && ev.key.keysym.sym == SDLK_q) {
                    quit = 1;
                    continue;
                }
                if (ev.type == SDL_KEYDOWN && !ev.key.repeat
                    && (ev.key.keysym.mod & KMOD_GUI)
                    && (ev.key.keysym.mod & KMOD_CTRL)
                    && ev.key.keysym.sym == SDLK_f) {
                    is_fs = !is_fs;
                    SDL_SetWindowFullscreen(win, is_fs ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                    SDL_ShowCursor(is_fs ? SDL_DISABLE : SDL_ENABLE);
                    dirty = 1;
                    continue;
                }
#endif
                if (ev.type == SDL_KEYDOWN && !ev.key.repeat
                    && (ev.key.keysym.sym == SDLK_F11
                        || (ev.key.keysym.sym == SDLK_RETURN
                            && (ev.key.keysym.mod & KMOD_ALT)))) {
                    is_fs = !is_fs;
                    SDL_SetWindowFullscreen(win, is_fs ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                    SDL_ShowCursor(is_fs ? SDL_DISABLE : SDL_ENABLE);
                    dirty = 1;
                    continue;
                }
                if (ev.type == SDL_KEYDOWN && !ev.key.repeat
                    && ev.key.keysym.sym == SDLK_F2) {
                    show_fps = !show_fps;
                    if (!show_fps)
                        SDL_SetWindowTitle(win, s_title);
                    else
                        t_title = 0; /* refresh title on next iteration */
                    continue;
                }

                /* Keys for the pad stand-in, and the window events that
                 * release them; it only reads the event. */
                xbox_InputSdlEvent(&ev);
                if (ev.type == SDL_QUIT)
                    quit = 1;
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
            px = s_slot[s_front].px;
            w = s_slot[s_front].w ? s_slot[s_front].w : FB_W;
            h = s_slot[s_front].h ? s_slot[s_front].h : FB_H;
            bpp = s_slot[s_front].bpp;
            pitch = w * bpp;
        } else if (!shown_seq && s_fb_va && s_fb_pitch) {
            /* No flip yet: the display surface, as the GDI window reads it. */
            if (s_fb_pitch >= FB_W * 8u && (s_aa_sy >= 2u || s_fb_pitch == 5120u)) {
                w = FB_W * 2u;
                h = FB_H * 2u;
            }
            bpp = s_fb_pitch / w;
            pitch = s_fb_pitch;
            if (bpp == 2 || bpp == 4)
                px = (const uint8_t *)((uintptr_t)s_fb_va + xbox_GetMemoryOffset());
        }
        if (px) {
            uint32_t pv_pitch = pitch, pv_bpp = bpp;
            const uint8_t *pv_px = sdl_apply_pvideo(px, w, h, bpp, pitch,
                                                    &pvideo_scratch,
                                                    &pvideo_scratch_cap,
                                                    &pv_pitch, &pv_bpp);
            if (pv_px) {
                px = pv_px;
                pitch = pv_pitch;
                bpp = pv_bpp;
            }
            if (!tex || w != tex_w || h != tex_h || bpp != tex_bpp) {
                if (tex)
                    SDL_DestroyTexture(tex);
                tex = SDL_CreateTexture(ren, bpp == 4 ? SDL_PIXELFORMAT_RGB888
                                                      : SDL_PIXELFORMAT_RGB565,
                                        SDL_TEXTUREACCESS_STREAMING,
                                        (int)w, (int)h);
                if (tex && !stretch)
                    SDL_RenderSetLogicalSize(ren, (int)w, (int)h);
                tex_w = w;
                tex_h = h;
                tex_bpp = bpp;
            }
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
        }

        now = now_ms();
        if (now - t_title >= 1000) {
            uint64_t f = __atomic_load_n(&s_flips, __ATOMIC_RELAXED);
            if (show_fps) {
                char tb[192];
                snprintf(tb, sizeof tb, "%s | %.1f FPS | %u draws", s_title,
                         t_title ? (double)(f - flips_title) * 1000.0 / (double)(now - t_title)
                                 : 0.0,
                         (unsigned)__atomic_load_n(&s_frame_draws, __ATOMIC_RELAXED));
                SDL_SetWindowTitle(win, tb);
            }
            t_title = now;
            flips_title = f;
        }
    }

    /* No present may be mid-publish (it pushes an SDL event) once SDL goes. */
    __atomic_store_n(&s_running, 0, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&s_in_present, __ATOMIC_SEQ_CST))
        sched_yield();
    fprintf(stderr, "  [FBWIN] %s\n", quit ? "window closed" : "guest returned");
    fflush(stdout);
    fflush(stderr);

    /* Window and renderer go first, on this thread as AppKit wants. SDL_Quit
     * is only safe once nothing else uses SDL: the USB and guest threads read
     * the game controllers, so with one open SDL stays up and exit()
     * reclaims it. The main-pump flag stays set, so those threads do not
     * start calling SDL_GameControllerUpdate while SDL goes down. */
    free(pvideo_scratch);
    free(s_pvideo_source);
    s_pvideo_source = NULL;
    SDL_EnableScreenSaver();
    SDL_ShowCursor(SDL_ENABLE);
    if (tex)
        SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    if (!xbox_InputAnyOpen())
        SDL_Quit();
    else
        SDL_QuitSubSystem(FBWIN_SDL_SUBSYSTEMS);
    if (quit)
        exit(0);
    return s_guest_rc;
}

#endif /* !_WIN32 */
