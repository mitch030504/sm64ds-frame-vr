/* port/wasm/host_linux/port_sdl.c -- the "port" imports of port_host.h on SDL2.
 *
 * One window with a renderer; present() streams the module's BGRX picture into a
 * texture. Events go back to the module in Win32 terms (WM_*, VK_*). The first game
 * controller is the pad, in XInput's layout (analog sticks, +y up). Sound is SDL's
 * queue: the module writes 16-bit PCM and asks how much has played. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <pthread.h>
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "coop.h"
#include "host.h"
#include "port_sdl.h"
#include "testaid.h"
#ifdef HOST_FRAME
#include "vr.h"                       /* host_frame: a headset may be the window */
#include "xr.h"
#else
#define xr_start() 0
#define xr_on() 0
#define xr_refresh(last, period, waiting) ((void)(last), (void)(period), (void)(waiting), 0)
#endif

typedef struct w2c_port P;

static int g_sdl_up;
static SDL_Window *g_win;
static SDL_Renderer *g_ren;
static SDL_Texture *g_tex;
static int g_tw, g_th;
static int g_vsync;
static SDL_GameController *g_pad[2];
/* The translated game reads the pads on a thread of its own, and SDL's list of them is not made for two at once: around every use of g_pad
   and that list. Recursive: events look at the devices too. */
static pthread_mutex_t g_pads = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
static SDL_JoystickID g_pad_id[2] = {-1, -1};
static SDL_Texture *g_tex2;             /* player 2's picture */
static int g_tw2, g_th2, g_dst2[4];
static SDL_AudioDeviceID g_audio;
static uint64_t g_audio_written;
static int g_audio_virtual;             /* SM64_HOST_TURBO: a device that follows the module's clock */
static uint64_t g_audio_bps, g_audio_done, g_audio_at;
static FILE *g_wav;                     /* SM64_HOST_WAV=FILE: everything the module plays */
static uint32_t g_wav_bytes;
static int g_close_requests;

/* What the display does with the pictures, one line a minute and one at the end: with
   vsync on, the hand-over waits while the picture before it still waits for its refresh. */
static struct {
    uint32_t n, waits, swap_n;
    double waited, longest, swap_sum, t0;
} g_out;

static double out_ms(void)
{
    return (double)SDL_GetPerformanceCounter() * 1000.0 / (double)SDL_GetPerformanceFrequency();
}

static void out_report(double now)
{
    if (g_out.n < 2 || now <= g_out.t0) return;
    fprintf(stderr, "[host] screen: %u pictures in %.1f s = %.2f a second, vsync %s; %u waited for the display (%.2f ms on average, %.2f the longest)\n",
            g_out.n, (now - g_out.t0) / 1000.0, g_out.n * 1000.0 / (now - g_out.t0), g_vsync ? "on" : "off",
            g_out.waits, g_out.waits ? g_out.waited / g_out.waits : 0.0, g_out.longest);
    memset(&g_out, 0, sizeof g_out);
    g_out.t0 = now;
}

/* the swap's own time; more than half a millisecond of it is the display's */
static uint32_t out_note(double before, double after)
{
    double w = after - before;
    if (!g_out.t0) g_out.t0 = before;
    ++g_out.n;
    if (!g_vsync || w < 0.5) w = 0;
    if (w > 0) {
        ++g_out.waits;
        g_out.waited += w;
        if (w > g_out.longest) g_out.longest = w;
        /* a display that holds every picture for 50 ms is not showing this window (minimised,
           another desktop); the game must not slow down for it */
        g_out.swap_sum += w;
        if (++g_out.swap_n == 30) {
            if (g_out.swap_sum / 30 > 50.0) {
                SDL_RenderSetVSync(g_ren, 0);
                g_vsync = 0;
                fprintf(stderr, "[host] screen: the display holds every picture for %.0f ms; vsync off\n", g_out.swap_sum / 30);
            }
            g_out.swap_n = 0;
            g_out.swap_sum = 0;
        }
    }
    if (after - g_out.t0 > 60000.0) out_report(after);
    return (uint32_t)(w * 1000.0);
}

/* Win32 message numbers (winuser.h) */
enum {
    WM_SIZE = 0x0005, WM_SETFOCUS = 0x0007, WM_KILLFOCUS = 0x0008, WM_CLOSE = 0x0010,
    WM_ACTIVATEAPP = 0x001C, WM_KEYDOWN = 0x0100, WM_KEYUP = 0x0101, WM_CHAR = 0x0102,
    WM_SYSKEYDOWN = 0x0104, WM_SYSKEYUP = 0x0105, WM_MOUSEMOVE = 0x0200, WM_LBUTTONDOWN = 0x0201,
    WM_LBUTTONUP = 0x0202, WM_RBUTTONDOWN = 0x0204, WM_RBUTTONUP = 0x0205, WM_MBUTTONDOWN = 0x0207,
    WM_MBUTTONUP = 0x0208, WM_MOUSEWHEEL = 0x020A,
};

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

static void wav_open(uint32_t rate, uint32_t channels)
{
    const char *path = getenv("SM64_HOST_WAV");
    if (!path || !*path || g_wav) return;
    g_wav = fopen(path, "wb");
    if (!g_wav) return;
    uint8_t h[44] = "RIFF\0\0\0\0WAVEfmt \20\0\0\0\1\0";
    h[22] = (uint8_t)channels;
    put32(h + 24, rate);
    put32(h + 28, rate * channels * 2);
    h[32] = (uint8_t)(channels * 2);
    h[34] = 16;
    memcpy(h + 36, "data", 4);
    fwrite(h, 1, 44, g_wav);
}

static void wav_close(void)
{
    if (!g_wav) return;
    uint8_t v[4];
    put32(v, g_wav_bytes + 36);
    fseek(g_wav, 4, SEEK_SET);
    fwrite(v, 1, 4, g_wav);
    put32(v, g_wav_bytes);
    fseek(g_wav, 40, SEEK_SET);
    fwrite(v, 1, 4, g_wav);
    fclose(g_wav);
    g_wav = NULL;
}

static void sdl_up(void)
{
    if (g_sdl_up) return;
    xr_start();
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
#ifdef __ANDROID__
    enum { PADS = 0 };                         /* SDL finds them through its own Java; the headset's come from OpenXR */
#else
    enum { PADS = SDL_INIT_GAMECONTROLLER };
#endif
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | PADS | SDL_INIT_EVENTS) != 0)
        host_fatal("SDL_Init: %s", SDL_GetError());
    g_sdl_up = 1;
}

void port_sdl_shutdown(void)
{
#ifdef HOST_FRAME
    xr_stop();
#endif
    if (!g_sdl_up || g_coop == 2) return;
    wav_close();
    if (g_audio) SDL_CloseAudioDevice(g_audio);
    for (int i = 0; i < 2; ++i)
        if (g_pad[i]) SDL_GameControllerClose(g_pad[i]);
    out_report(out_ms());
    if (g_tex) SDL_DestroyTexture(g_tex);
    if (g_ren) SDL_DestroyRenderer(g_ren);
    if (g_win) SDL_DestroyWindow(g_win);
    g_audio = 0;
    g_pad[0] = g_pad[1] = NULL;
    g_tex = g_tex2 = NULL;
    g_ren = NULL;
    g_win = NULL;
    SDL_Quit();
    g_sdl_up = 0;
}

/* ----------------------------------------------------------------- window */
u32 w2c_port_window_open(P *p, u32 w, u32 h, u32 title)
{
    (void)p;
    char t[256];
    sdl_up();
    mem_cstr(title, t, sizeof t);
    if (g_win || xr_on()) return 1;
    /* SM64_HOST_HIDDEN=1 (a test aid): the real driver and renderer, but the window never shows */
    const char *hide = getenv("SM64_HOST_HIDDEN");
    /* SM64_HOST_WINDOW=1280x720: that size whatever the game asks for, as on the PS3 */
    const char *size = getenv("SM64_HOST_WINDOW");
    unsigned fw, fh;
    if (size && sscanf(size, "%ux%u", &fw, &fh) == 2) { w = fw; h = fh; }
    g_win = SDL_CreateWindow(t[0] ? t : "SM64DS", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                             (int)w ? (int)w : 1024, (int)h ? (int)h : 768,
                             SDL_WINDOW_RESIZABLE | (hide && hide[0] == '1' ? SDL_WINDOW_HIDDEN : 0));
    if (!g_win) {
        fprintf(stderr, "[host] SDL_CreateWindow: %s\n", SDL_GetError());
        return 0;
    }
    /* A picture goes up at the display's next refresh and no refresh shows half of two
       (SM64_HOST_VSYNC=0: at once). Not for a hidden run: SDL would act out a display's
       pace there, and testaid.c has its own. */
    const char *vs = getenv("SM64_HOST_VSYNC"), *drv = SDL_GetCurrentVideoDriver();
    g_vsync = !(vs && vs[0] == '0') && !(drv && !strcmp(drv, "dummy"));
    g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_ACCELERATED | (g_vsync ? SDL_RENDERER_PRESENTVSYNC : 0));
    if (!g_ren) {
        g_vsync = 0;
        g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!g_ren) {
        fprintf(stderr, "[host] SDL_CreateRenderer: %s\n", SDL_GetError());
        return 0;
    }
    SDL_SetRenderDrawColor(g_ren, 0, 0, 0, 255);
    SDL_RenderClear(g_ren);
    SDL_RenderPresent(g_ren);
    return 1;
}

void w2c_port_window_size(P *p, u32 pw, u32 ph)
{
    (void)p;
    int w = 0, h = 0;
    if (g_coop == 2) coop_window(&w, &h);
#ifdef HOST_FRAME
    else if (xr_on()) xr_window(&w, &h);
#endif
    else if (g_win) SDL_GetWindowSize(g_win, &w, &h);
    if (g_coop == 1) w /= 2;
    if (pw && mem_ok(pw, 4)) st32(pw, (u32)w);
    if (ph && mem_ok(ph, 4)) st32(ph, (u32)h);
}

/* player 2's half: the newest picture it has, or the one before once more */
static void draw_p2(const uint32_t *px, int w, int h, int half)
{
    if (px) {
        if (!g_tex2 || g_tw2 != w || g_th2 != h) {
            if (g_tex2) SDL_DestroyTexture(g_tex2);
            g_tex2 = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
            if (!g_tex2) return;
            SDL_SetTextureBlendMode(g_tex2, SDL_BLENDMODE_NONE);
            g_tw2 = w;
            g_th2 = h;
        }
        SDL_UpdateTexture(g_tex2, NULL, px, w * 4);
    }
    if (!g_tex2) return;
    SDL_Rect d = {half + g_dst2[0], g_dst2[1], g_dst2[2], g_dst2[3]};
    SDL_RenderCopy(g_ren, g_tex2, NULL, &d);
}

/* a test's picture of the whole screen: the two halves side by side, at the source's size */
static uint32_t aid_both(const uint32_t *a, int aw, int ah, int apitch, const uint32_t *b, int bw, int bh)
{
    static uint32_t *px;
    static size_t cap;
    if (!aid_wants()) return aid_present(NULL, aw, ah, apitch);
    const int w = aw + (b ? bw : 0), h = b && bh > ah ? bh : ah;
    if ((size_t)w * (size_t)h > cap) px = realloc(px, (cap = (size_t)w * (size_t)h) * 4);
    memset(px, 0, (size_t)w * (size_t)h * 4);
    for (int y = 0; y < ah; ++y) memcpy(px + (size_t)y * (size_t)w, (const uint8_t *)a + (size_t)y * (size_t)apitch, (size_t)aw * 4);
    for (int y = 0; b && y < bh; ++y) memcpy(px + (size_t)y * (size_t)w + aw, b + (size_t)y * (size_t)bw, (size_t)bw * 4);
    return aid_present(px, w, h, w * 4);
}

void port_sdl_split(int on)
{
    int w = 0, h = 0;
    if (g_tex2) SDL_DestroyTexture(g_tex2);
    g_tex2 = NULL;
    if (g_win) SDL_GetWindowSize(g_win, &w, &h);
    if (on) coop_half(w, h);
}

uint64_t port_sdl_audio_written(void) { return g_audio_written; }

static void devices(void);

#ifdef HOST_FRAME
/* Nobody looks: the game stands still, without a sound, until somebody does. */
static uint32_t wait_for_player(void)
{
    if (!xr_away()) return 0;
    const uint64_t t = host_clock_ns(0);
    if (g_audio) SDL_PauseAudioDevice(g_audio, 1);
    while (xr_away()) host_sleep_ns(20000000);
    if (g_audio) SDL_PauseAudioDevice(g_audio, 0);
    host_log("[xr] the game stood still for %.1f s: nobody was looking\n", (double)(host_clock_ns(0) - t) * 1e-9);
    host_clock_hold(host_clock_ns(0) - t);
    return 0;
}

uint32_t host_presented(void)
{
    devices();
    return wait_for_player();
}

static u32 present_xr(u32 src, u32 sw, u32 sh, int32_t stride, const int dst[4])
{
    const int64_t last = (int64_t)src + (int64_t)(sh - 1) * stride;
    if (last < 0 || !mem_ok((u32)last, 4ull * sw) || !mem_ok(src, 4ull * sw)) return 0;
    const uint32_t waited = aid_present((const uint32_t *)(const void *)mem_at(src, 4u * sw), (int)sw, (int)sh, stride);
    xr_picture(mem_at(src, 4u * sw), stride, (int)sw, (int)sh, dst);
    vr_flat();
    return waited + host_presented();
}
#endif

u32 w2c_port_present(P *p, u32 src, u32 sw, u32 sh, u32 stride_u, u32 dx, u32 dy, u32 dw, u32 dh)
{
    (void)p;
    if (!sw || !sh || sw > 8192 || sh > 8192) return 0;
    int32_t stride = (int32_t)stride_u;
#ifdef HOST_FRAME
    if (xr_on()) {
        return present_xr(src, sw, sh, stride, (const int[4]){(int)dx, (int)dy, (int)dw, (int)dh});
    }
#endif
    if (!g_ren) return 0;
    if (g_coop == 2) {
        const int64_t last = (int64_t)src + (int64_t)(sh - 1) * stride;
        if (last < 0 || !mem_ok((u32)last, 4ull * sw) || !mem_ok(src, 4ull * sw)) return 0;
        const int at[4] = {(int)dx, (int)dy, (int)dw, (int)dh};
        return coop_present(mem_at(src, 4u * sw), stride, (int)sw, (int)sh, at);
    }
    devices();
    if (!g_tex || g_tw != (int)sw || g_th != (int)sh) {
        if (g_tex) SDL_DestroyTexture(g_tex);
        g_tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, (int)sw, (int)sh);
        if (!g_tex) return 0;
        SDL_SetTextureBlendMode(g_tex, SDL_BLENDMODE_NONE);   /* X is not alpha */
        g_tw = (int)sw;
        g_th = (int)sh;
    }
    void *pix;
    int pitch;
    if (SDL_LockTexture(g_tex, NULL, &pix, &pitch) != 0) return 0;
    for (u32 y = 0; y < sh; ++y) {
        int64_t row = (int64_t)src + (int64_t)y * stride;   /* stride < 0: bottom-up rows */
        uint8_t *dst = (uint8_t *)pix + (size_t)y * (size_t)pitch;
        if (row < 0 || !mem_ok((u32)row, 4ull * sw)) memset(dst, 0, 4u * sw);
        else memcpy(dst, mem_at((u32)row, 4u * sw), 4u * sw);
    }
    int w2 = 0, h2 = 0;
    const uint32_t *px2 = g_coop == 1 ? coop_picture(&w2, &h2, g_dst2) : NULL;
    uint32_t waited = g_coop == 1 ? aid_both(pix, (int)sw, (int)sh, pitch, px2, w2, h2)
                                  : aid_present(pix, (int)sw, (int)sh, pitch);
    SDL_Rect d = {(int)(int32_t)dx, (int)(int32_t)dy, (int)(int32_t)dw, (int)(int32_t)dh};
    /* with the last picture still waiting, a driver may hold any of these calls, not only the swap */
    double before = out_ms();
    SDL_UnlockTexture(g_tex);
    SDL_RenderClear(g_ren);
    SDL_RenderCopy(g_ren, g_tex, NULL, &d);
    if (g_coop == 1) {
        int ww = 0, wh = 0;
        SDL_GetWindowSize(g_win, &ww, &wh);
        draw_p2(px2, w2, h2, ww / 2);
        if (px2) coop_picture_done();
    }
    SDL_RenderPresent(g_ren);
    return waited + out_note(before, out_ms());
}

/* ----------------------------------------------------------------- keyboard */
static int vk_of(SDL_Scancode s)
{
    if (s >= SDL_SCANCODE_A && s <= SDL_SCANCODE_Z) return 'A' + (s - SDL_SCANCODE_A);
    if (s >= SDL_SCANCODE_1 && s <= SDL_SCANCODE_9) return '1' + (s - SDL_SCANCODE_1);
    if (s == SDL_SCANCODE_0) return '0';
    if (s >= SDL_SCANCODE_F1 && s <= SDL_SCANCODE_F12) return 0x70 + (s - SDL_SCANCODE_F1);
    if (s >= SDL_SCANCODE_KP_1 && s <= SDL_SCANCODE_KP_9) return 0x61 + (s - SDL_SCANCODE_KP_1);
    switch (s) {
    case SDL_SCANCODE_KP_0: return 0x60;
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return 0x0D;
    case SDL_SCANCODE_ESCAPE: return 0x1B;
    case SDL_SCANCODE_BACKSPACE: return 0x08;
    case SDL_SCANCODE_TAB: return 0x09;
    case SDL_SCANCODE_SPACE: return 0x20;
    case SDL_SCANCODE_LEFT: return 0x25;
    case SDL_SCANCODE_UP: return 0x26;
    case SDL_SCANCODE_RIGHT: return 0x27;
    case SDL_SCANCODE_DOWN: return 0x28;
    case SDL_SCANCODE_LSHIFT: return 0xA0;
    case SDL_SCANCODE_RSHIFT: return 0xA1;
    case SDL_SCANCODE_LCTRL: return 0xA2;
    case SDL_SCANCODE_RCTRL: return 0xA3;
    case SDL_SCANCODE_LALT: return 0xA4;
    case SDL_SCANCODE_RALT: return 0xA5;
    case SDL_SCANCODE_INSERT: return 0x2D;
    case SDL_SCANCODE_DELETE: return 0x2E;
    case SDL_SCANCODE_HOME: return 0x24;
    case SDL_SCANCODE_END: return 0x23;
    case SDL_SCANCODE_PAGEUP: return 0x21;
    case SDL_SCANCODE_PAGEDOWN: return 0x22;
    case SDL_SCANCODE_PAUSE: return 0x13;
    case SDL_SCANCODE_CAPSLOCK: return 0x14;
    case SDL_SCANCODE_PRINTSCREEN: return 0x2C;
    case SDL_SCANCODE_SCROLLLOCK: return 0x91;
    case SDL_SCANCODE_NUMLOCKCLEAR: return 0x90;
    case SDL_SCANCODE_KP_MULTIPLY: return 0x6A;
    case SDL_SCANCODE_KP_PLUS: return 0x6B;
    case SDL_SCANCODE_KP_MINUS: return 0x6D;
    case SDL_SCANCODE_KP_PERIOD: return 0x6E;
    case SDL_SCANCODE_KP_DIVIDE: return 0x6F;
    case SDL_SCANCODE_SEMICOLON: return 0xBA;
    case SDL_SCANCODE_EQUALS: return 0xBB;
    case SDL_SCANCODE_COMMA: return 0xBC;
    case SDL_SCANCODE_MINUS: return 0xBD;
    case SDL_SCANCODE_PERIOD: return 0xBE;
    case SDL_SCANCODE_SLASH: return 0xBF;
    case SDL_SCANCODE_GRAVE: return 0xC0;
    case SDL_SCANCODE_LEFTBRACKET: return 0xDB;
    case SDL_SCANCODE_BACKSLASH: return 0xDC;
    case SDL_SCANCODE_RIGHTBRACKET: return 0xDD;
    case SDL_SCANCODE_APOSTROPHE: return 0xDE;
    default: return 0;
    }
}

int host_vk_by_name(const char *name) { return vk_of(SDL_GetScancodeFromName(name)); }

u32 w2c_port_key_state(P *p, u32 vk)
{
    (void)p;
    if (vk > 6 && coop_key((int)vk)) return 0x8000;
    if (g_coop == 2) return 0;
    if (vk == 1 && aid_key(1)) return 0x8000;
#ifdef HOST_FRAME
    if (vk == 1 && xr_on()) return xr_pen() ? 0x8000 : 0;
#endif
    if (!g_sdl_up) return 0;
    if (vk >= 1 && vk <= 4) {   /* VK_LBUTTON, VK_RBUTTON, VK_CANCEL, VK_MBUTTON */
        Uint32 b = SDL_GetMouseState(NULL, NULL);
        if ((vk == 1 && (b & SDL_BUTTON_LMASK)) || (vk == 2 && (b & SDL_BUTTON_RMASK)) ||
            (vk == 4 && (b & SDL_BUTTON_MMASK)))
            return 0x8000;
    }
    return 0;
}

/* ----------------------------------------------------------------- events */
static u32 lparam_xy(int x, int y) { return ((u32)(uint16_t)(int16_t)x) | ((u32)(uint16_t)(int16_t)y << 16); }

static u32 mk_buttons(Uint32 s)
{
    return ((s & SDL_BUTTON_LMASK) ? 1u : 0) | ((s & SDL_BUTTON_RMASK) ? 2u : 0) |
           ((s & SDL_BUTTON_MMASK) ? 0x10u : 0) |
           ((SDL_GetModState() & KMOD_SHIFT) ? 4u : 0) | ((SDL_GetModState() & KMOD_CTRL) ? 8u : 0);
}

static void pad_open(int index)
{
    if (!SDL_IsGameController(index)) return;
    const SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(index);
    const int at = !g_pad[0] ? 0 : !g_pad[1] ? 1 : -1;
    if (at < 0 || (g_pad[0] && g_pad_id[0] == id) || (g_pad[1] && g_pad_id[1] == id)) return;
    g_pad[at] = SDL_GameControllerOpen(index);
    if (g_pad[at]) {
        g_pad_id[at] = id;
        fprintf(stderr, "[host] controller %d: %s\n", at + 1, SDL_GameControllerName(g_pad[at]));
    }
}

static u32 poll_event(u32 ev)
{
    if (!g_sdl_up || !mem_ok(ev, 12)) return 0;
    if (g_coop == 2) {
        uint32_t m, w, l;
        if (!coop_event(&m, &w, &l)) return 0;
        st32(ev, m);
        st32(ev + 4, w);
        st32(ev + 8, l);
        return 1;
    }
    devices();
    int aw, ah;
    if (g_win && aid_window(&aw, &ah)) SDL_SetWindowSize(g_win, aw, ah);
    u32 amsg, awp, alp;
    if (aid_poll(&amsg, &awp, &alp)
#ifdef HOST_FRAME
        || (xr_on() && xr_event(&amsg, &awp, &alp))
#endif
    ) {
        st32(ev, amsg);
        st32(ev + 4, awp);
        st32(ev + 8, alp);
        return 1;
    }
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        u32 msg = 0, wp = 0, lp = 0;
        switch (e.type) {
        case SDL_QUIT:
            /* the module closes its window on WM_CLOSE; if it keeps ignoring us, go */
            if (++g_close_requests >= 3) host_exit(0);
            msg = WM_CLOSE;
            break;
        case SDL_WINDOWEVENT:
            switch (e.window.event) {
            case SDL_WINDOWEVENT_SIZE_CHANGED:
                msg = WM_SIZE;
                lp = lparam_xy(e.window.data1, e.window.data2);
                if (g_coop == 1) {
                    coop_half(e.window.data1, e.window.data2);
                    lp = lparam_xy(e.window.data1 / 2, e.window.data2);
                    coop_event_for_p2(msg, 0, lp);
                }
                break;
            case SDL_WINDOWEVENT_MINIMIZED:
                msg = WM_SIZE;
                wp = 1;   /* SIZE_MINIMIZED */
                break;
            case SDL_WINDOWEVENT_FOCUS_GAINED:
                msg = WM_ACTIVATEAPP;
                wp = 1;
                if (g_coop == 1) coop_event_for_p2(msg, wp, 0);
                break;
            case SDL_WINDOWEVENT_FOCUS_LOST:
                msg = WM_ACTIVATEAPP;
                wp = 0;
                if (g_coop == 1) coop_event_for_p2(msg, wp, 0);
                break;
            }
            break;
        case SDL_KEYDOWN:
        case SDL_KEYUP: {
            int vk = vk_of(e.key.keysym.scancode);
            if (!vk) break;
            int up = e.type == SDL_KEYUP;
            int alt = (e.key.keysym.mod & KMOD_ALT) != 0 || vk == 0xA4 || vk == 0xA5;
            msg = up ? (alt ? WM_SYSKEYUP : WM_KEYUP) : (alt ? WM_SYSKEYDOWN : WM_KEYDOWN);
            wp = (u32)aid_vk_msg(vk);
            lp = 1u | ((u32)(e.key.keysym.scancode & 0xFF) << 16) | (alt ? 1u << 29 : 0) |
                 ((up || e.key.repeat) ? 1u << 30 : 0) | (up ? 1u << 31 : 0);
            break;
        }
        case SDL_MOUSEMOTION:
            msg = WM_MOUSEMOVE;
            wp = mk_buttons(e.motion.state);
            lp = lparam_xy(e.motion.x, e.motion.y);
            break;
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP: {
            int down = e.type == SDL_MOUSEBUTTONDOWN;
            if (e.button.button == SDL_BUTTON_LEFT) msg = down ? WM_LBUTTONDOWN : WM_LBUTTONUP;
            else if (e.button.button == SDL_BUTTON_RIGHT) msg = down ? WM_RBUTTONDOWN : WM_RBUTTONUP;
            else if (e.button.button == SDL_BUTTON_MIDDLE) msg = down ? WM_MBUTTONDOWN : WM_MBUTTONUP;
            wp = mk_buttons(SDL_GetMouseState(NULL, NULL));
            lp = lparam_xy(e.button.x, e.button.y);
            break;
        }
        case SDL_MOUSEWHEEL: {
            int x, y;
            SDL_GetMouseState(&x, &y);
            msg = WM_MOUSEWHEEL;
            wp = (u32)(uint16_t)(int16_t)(e.wheel.y * 120) << 16;
            lp = lparam_xy(x, y);
            break;
        }
        case SDL_CONTROLLERDEVICEADDED:
            pad_open(e.cdevice.which);
            break;
        case SDL_CONTROLLERDEVICEREMOVED:
            for (int k = 0; k < 2; ++k)
                if (g_pad[k] && e.cdevice.which == g_pad_id[k]) {
                    SDL_GameControllerClose(g_pad[k]);
                    g_pad[k] = NULL;
                    g_pad_id[k] = -1;
                    for (int i = 0; i < SDL_NumJoysticks(); ++i) pad_open(i);
                }
            break;
        }
        if (msg) {
            st32(ev, msg);
            st32(ev + 4, wp);
            st32(ev + 8, lp);
            return 1;
        }
    }
    return 0;
}

u32 w2c_port_poll_event(P *p, u32 ev)
{
    (void)p;
    pthread_mutex_lock(&g_pads);
    const u32 any = poll_event(ev);
    pthread_mutex_unlock(&g_pads);
    return any;
}

/* ----------------------------------------------------------------- controller */
static void pad_now(int k, CoopPad *out)
{
    memset(out, 0, sizeof *out);
    if (aid_pad(k, &out->buttons, &out->lx, &out->ly)) {
        out->connected = 1;
        return;
    }
#ifdef HOST_FRAME
    if (k == 0 && xr_on() && xr_pad(out)) return;
#endif
    if (!g_sdl_up) return;
    if (!g_pad[0])
        for (int i = 0; i < SDL_NumJoysticks() && !g_pad[0]; ++i) pad_open(i);
    SDL_GameController *c = g_pad[k];
    if (!c || !SDL_GameControllerGetAttached(c)) return;
    static const struct { SDL_GameControllerButton b; u32 x; } map[] = {
        {SDL_CONTROLLER_BUTTON_DPAD_UP, 0x0001},   {SDL_CONTROLLER_BUTTON_DPAD_DOWN, 0x0002},
        {SDL_CONTROLLER_BUTTON_DPAD_LEFT, 0x0004}, {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, 0x0008},
        {SDL_CONTROLLER_BUTTON_START, 0x0010},     {SDL_CONTROLLER_BUTTON_BACK, 0x0020},
        {SDL_CONTROLLER_BUTTON_LEFTSTICK, 0x0040}, {SDL_CONTROLLER_BUTTON_RIGHTSTICK, 0x0080},
        {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, 0x0100}, {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, 0x0200},
        {SDL_CONTROLLER_BUTTON_GUIDE, 0x0400},     {SDL_CONTROLLER_BUTTON_A, 0x1000},
        {SDL_CONTROLLER_BUTTON_B, 0x2000},         {SDL_CONTROLLER_BUTTON_X, 0x4000},
        {SDL_CONTROLLER_BUTTON_Y, 0x8000},
    };
    for (size_t i = 0; i < sizeof map / sizeof map[0]; ++i)
        if (SDL_GameControllerGetButton(c, map[i].b)) out->buttons |= map[i].x;
    const int lt = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERLEFT);
    const int rt = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
#define FLIP(v) ((int16_t)((v) <= -32767 ? 32767 : -(v)))   /* SDL +y is down, XInput +y is up */
    out->connected = 1;
    out->lt = (uint8_t)(lt <= 0 ? 0 : lt * 255 / 32767);
    out->rt = (uint8_t)(rt <= 0 ? 0 : rt * 255 / 32767);
    out->lx = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTX);
    out->ly = FLIP(SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTY));
    out->rx = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_RIGHTX);
    out->ry = FLIP(SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_RIGHTY));
#undef FLIP
}

/* what is pressed now, for coop.c to give to the players */
static void devices(void)
{
    static int vk_table[SDL_NUM_SCANCODES], made;
    CoopPad pad[2];
    uint8_t keys[256] = {0};
    if (g_coop == 2) return;
    if (!made) {
        for (int s = 0; s < SDL_NUM_SCANCODES; ++s) vk_table[s] = vk_of((SDL_Scancode)s);
        made = 1;
    }
    pthread_mutex_lock(&g_pads);
    for (int k = 0; k < 2; ++k) pad_now(k, &pad[k]);
    pthread_mutex_unlock(&g_pads);
    int n = 0;
    const Uint8 *ks = g_sdl_up ? SDL_GetKeyboardState(&n) : NULL;
    for (int s = 0; s < n && s < SDL_NUM_SCANCODES; ++s)
        if (ks[s] && vk_table[s]) keys[vk_table[s]] = keys[aid_vk_msg(vk_table[s])] = 1;
    for (int v = 8; v < 256; ++v)
        if (aid_key(v)) keys[v] = 1;
    coop_devices(pad, keys);
}

u32 w2c_port_pad_read(P *p, u32 index, u32 out)
{
    (void)p;
    if (!mem_ok(out, 20)) return 0;
    mem_zero(out, 20);
    if (index) return 0;
    CoopPad c;
    devices();
    coop_pad(&c);
    if (!c.connected) return 0;
    st32(out + 0, 1);
    st32(out + 4, c.buttons);
    st8(out + 8, c.lt);
    st8(out + 9, c.rt);
    st16(out + 12, (uint16_t)c.lx);
    st16(out + 14, (uint16_t)c.ly);
    st16(out + 16, (uint16_t)c.rx);
    st16(out + 18, (uint16_t)c.ry);
    return 1;
}

/* ----------------------------------------------------------------- sound */
u32 w2c_port_audio_open(P *p, u32 rate, u32 channels)
{
    (void)p;
    if (g_coop == 2) return 1;
    sdl_up();
    if (g_audio || g_audio_virtual) return 1;
    wav_open(rate, channels);
    if (host_turbo()) {
        g_audio_virtual = 1;
        g_audio_bps = (uint64_t)rate * channels * 2;
        g_audio_written = g_audio_done = 0;
        g_audio_at = host_now_ns();
        return 1;
    }
    SDL_AudioSpec want, have;
    memset(&want, 0, sizeof want);
    want.freq = (int)rate;
    want.format = AUDIO_S16LSB;
    want.channels = (Uint8)channels;
    want.samples = 1024;
    g_audio = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);   /* SDL converts to the device */
    if (!g_audio) {
        fprintf(stderr, "[host] audio: %s\n", SDL_GetError());
        return 0;
    }
    g_audio_written = 0;
    SDL_PauseAudioDevice(g_audio, 0);
    return 1;
}

static void virtual_audio_run(void)
{
    uint64_t now = host_now_ns();
    uint64_t due = (now - g_audio_at) / 1000 * g_audio_bps / 1000000;
    g_audio_at = now;
    if (due > g_audio_written - g_audio_done) due = g_audio_written - g_audio_done;
    g_audio_done += due;
}

void w2c_port_audio_write(P *p, u32 pcm, u32 bytes)
{
    (void)p;
    if ((!g_audio && !g_audio_virtual) || !bytes || !mem_ok(pcm, bytes)) return;
    if (g_coop == 2) {
        coop_audio_write(mem_at(pcm, bytes), bytes);
        return;
    }
    const void *out = mem_at(pcm, bytes);
    static int16_t mixed[32768];
    if (g_coop == 1 && bytes <= sizeof mixed) {
        memcpy(mixed, out, bytes);
        coop_mix(mixed, bytes);
        out = mixed;
    }
    if (g_wav) g_wav_bytes += (uint32_t)fwrite(out, 1, bytes, g_wav);
    if (g_audio_virtual) {
        virtual_audio_run();
        g_audio_written += bytes;
        return;
    }
    if (SDL_QueueAudio(g_audio, out, bytes) == 0) g_audio_written += bytes;
}

u64 w2c_port_audio_played(P *p)
{
    (void)p;
    if (g_coop == 2) return coop_audio_played();
    if (g_audio_virtual) {
        virtual_audio_run();
        return g_audio_done & ~3ull;
    }
    if (!g_audio) return g_audio_written;
    uint64_t queued = SDL_GetQueuedAudioSize(g_audio);
    return g_audio_written > queued ? g_audio_written - queued : 0;
}

void w2c_port_audio_close(P *p)
{
    (void)p;
    if (g_coop == 2) return;
    if (g_audio) SDL_CloseAudioDevice(g_audio);
    g_audio = 0;
}

/* ----------------------------------------------------------------- odds and ends */
void w2c_port_log(P *p, u32 line)
{
    (void)p;
    char buf[2048];
    mem_cstr(line, buf, sizeof buf);
    size_t n = strlen(buf);
    fprintf(stderr, "%s%s", buf, n && buf[n - 1] == '\n' ? "" : "\n");
}

void w2c_port_fatal(P *p, u32 why)
{
    (void)p;
    char buf[2048];
    mem_cstr(why, buf, sizeof buf);
    host_fatal("module: %s", buf);
}

#ifndef HOST_FRAME   /* host_frame/port_frame.c has its own */
/* This host lets the game draw its own 3D: the reference the PS3's picture is compared with. */
u32 w2c_port_gpu_ready(struct w2c_port *p) { (void)p; return 0; }
u32 w2c_port_gpu_draw(struct w2c_port *p, u32 f) { (void)p; (void)f; return 0; }
void w2c_port_gpu_read(struct w2c_port *p, u32 fb, u32 cover) { (void)p; (void)fb; (void)cover; }
u32 w2c_port_gpu_card_ok(struct w2c_port *p) { (void)p; return 0; }
u32 w2c_port_gpu_present(struct w2c_port *p, u32 c) { (void)p; (void)c; return (u32)-1; }
u32 w2c_port_gpu_settle(struct w2c_port *p, u32 s) { (void)p; (void)s; return 0; }
u32 w2c_port_gpu_compose(struct w2c_port *p, u32 c) { (void)p; (void)c; return 0; }
u32 w2c_port_gpu_show(struct w2c_port *p, u32 s) { (void)p; (void)s; return (u32)-1; }
#endif
u32 w2c_port_spu_mix(struct w2c_port *p, u32 at, u32 n, u32 s) { (void)p; (void)at; (void)n; (void)s; return 0; }
u32 w2c_port_spu_sub(struct w2c_port *p, u32 at, u32 n) { (void)p; (void)at; (void)n; return 0; }
u32 w2c_port_core_meter(struct w2c_port *p, u32 at, u32 n) { (void)p; (void)at; (void)n; return 0; }   /* no meter here */
/* no SPUs here. SM64_HOST_FAKE_SUB_START=1 takes the job anyway and then says the processors gave up, so the module draws
   the rows in ppu_scanout_sub_finish: the late half of the early bottom screen, run on this machine (the same pictures) */
u32 w2c_port_spu_sub_start(struct w2c_port *p, u32 at, u32 n)
{
    static int fake = -1;
    (void)p; (void)at; (void)n;
    if (fake < 0) { const char *e = getenv("SM64_HOST_FAKE_SUB_START"); fake = e && *e == '1'; }
    return (u32)fake;
}
u32 w2c_port_spu_sub_wait(struct w2c_port *p) { (void)p; return 0; }
u32 w2c_port_screen_size(struct w2c_port *p) { (void)p; return 0; }
/* the headset says when it takes a picture; SDL does not: then the steps go by the clock */
u32 w2c_port_refresh(struct w2c_port *p, u32 at)
{
    (void)p;
    int64_t t[4] = {0};             /* PortHostRefresh: last, period, free, waiting */
    int waiting;
    if (!xr_refresh(&t[0], &t[1], &waiting) || !mem_ok(at, sizeof t)) return 0;
    t[2] = t[0] + (waiting + 1) * t[1];
    t[3] = waiting;
    memcpy(mem_at(at, sizeof t), t, sizeof t);
    return 1;
}
void w2c_port_touch(struct w2c_port *p, u32 a) { (void)p; (void)a; }
void w2c_port_touch_w(struct w2c_port *p, u32 a) { (void)p; (void)a; }
u64 w2c_port_tb(struct w2c_port *p) { (void)p; struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000000000ull + (u64)t.tv_nsec; }
u64 w2c_port_tb_hz(struct w2c_port *p) { (void)p; return 1000000000ull; }
u32 w2c_port_present_repeat_skip(struct w2c_port *p) { (void)p; return 0; }   /* every picture is handed over, as before */   /* a window, not a television: not shown */
u32 w2c_port_spu_blit(struct w2c_port *p, u32 at, u32 n) { (void)p; (void)at; (void)n; return 0; }
