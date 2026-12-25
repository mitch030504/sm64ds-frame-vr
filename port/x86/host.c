/* port/x86/host.c -- the headset (port/wasm/host_frame, host_linux/port_sdl.c) as the program's window, pads, sound and display.
   X86_SIZE=1280x720 keeps all of it out: win_ui.c's window that nobody sees. */
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <SDL.h>
#include "coop.h"
#include "host.h"
#include "port_sdl.h"
#include "testaid.h"
#include "xr.h"
#include "run.h"
#include "host_x86.h"

w2c_sm64 g_inst = {{(uint8_t *)X86_AT, 1ull << 32}};
int g_trace, g_coop;

/* ---------------------------------------------------------------- what the shared files ask for (host.h) */
void host_log(const char *f, ...) { va_list v; va_start(v, f); vfprintf(stderr, f, v); va_end(v); }
void host_exit(int code) { port_sdl_shutdown(); fflush(NULL); _exit(code); }
void host_fatal(const char *f, ...) { va_list v; va_start(v, f); fprintf(stderr, "\n[host] fatal: "); vfprintf(stderr, f, v); fputc('\n', stderr); va_end(v); fflush(NULL); _exit(71); }
uint64_t host_clock_ns(int real) { struct timespec t; clock_gettime(real ? CLOCK_REALTIME : CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec; }
void host_sleep_ns(uint64_t ns) { struct timespec t = {(time_t)(ns / 1000000000u), (long)(ns % 1000000000u)}; while (nanosleep(&t, &t) && errno == EINTR) { } }
int host_turbo(void) { return 0; }
uint64_t host_now_ns(void) { return host_clock_ns(0); }
void host_clock_hold(uint64_t ns) { (void)ns; }       /* shortcut: the program's clock goes on while the headset is off; it catches up a few ticks at most. Take the time out of win_now if a pause is ever felt */

/* one player at a time on one headset: none of coop.c */
static CoopPad g_pad; static uint8_t g_key[256];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
void coop_devices(const CoopPad pad[2], const uint8_t keys[256]) { pthread_mutex_lock(&g_lock); g_pad = pad[0].connected ? pad[0] : pad[1]; memcpy(g_key, keys, sizeof g_key); pthread_mutex_unlock(&g_lock); }
void coop_pad(CoopPad *p) { pthread_mutex_lock(&g_lock); *p = g_pad; pthread_mutex_unlock(&g_lock); }
int coop_key(int vk) { return g_key[vk & 255]; }
void coop_half(int w, int h) { (void)w; (void)h; }
void coop_event_for_p2(uint32_t m, uint32_t w, uint32_t l) { (void)m; (void)w; (void)l; }
const uint32_t *coop_picture(int *w, int *h, int d[4]) { (void)w; (void)h; (void)d; return NULL; }
void coop_picture_done(void) { }
void coop_mix(int16_t *p, uint32_t n) { (void)p; (void)n; }
uint32_t coop_present(const uint8_t *r, int64_t s, int w, int h, const int d[4]) { (void)r; (void)s; (void)w; (void)h; (void)d; return 0; }
void coop_window(int *w, int *h) { (void)w; (void)h; }
int coop_event(uint32_t *m, uint32_t *w, uint32_t *l) { (void)m; (void)w; (void)l; return 0; }
void coop_audio_write(const void *p, uint32_t n) { (void)p; (void)n; }
uint64_t coop_audio_played(void) { return 0; }

/* before the program sees its environment */
void host_start(void)
{
    if (!host_on()) return;
    setenv("SM64DS_PAD_BACKEND", "xinput", 0);        /* the SDL inside the program wants a real Windows */
    setenv("SM64DS_IP_MT", "0", 0);                   /* the pictures between two ticks come through vr_game.c's hooks */
    setenv("SM64DS_PRESENTER", "0", 0);
    setenv("SM64DS_WIPE_EDGE", "0", 0);               /* 70 ms for a finer edge of a wipe's sheet, which two eyes never get to see (HOOK_wipe_render) */
    char root[4200]; snprintf(root, sizeof root, "Z:%s", win_dir); setenv("SM64DS_ASSET_ROOT", root, 0);
    if (access("settings.json", F_OK)) {              /* the first start; from then on the settings page has the word. The pointer is the stylus and stays free */
        FILE *f = fopen("settings.json", "w");
        if (f) { fputs("{\n  \"FrameRate\": 120,\n  \"SmoothMotion\": true,\n  \"RenderScale\": 4,\n  \"MinigameHiRes\": 1,\n  \"MouseCapture\": false\n}\n", f); fclose(f); }
    }
    aid_init();
}
/* ---------------------------------------------------------------- the window (win_ui.c asks) */
static int g_open; static u32 g_ev;
int host_on(void) { static int on = -1; if (on < 0) on = !getenv("X86_SIZE"); return on; }
int host_open(u32 title, u32 *w, u32 *h)
{
    if (!host_on() || !w2c_port_window_open(NULL, *w, *h, title)) return 0;
    g_open = 1; g_ev = heap_get(64); win_end = port_sdl_shutdown;
    host_size(w, h);
    return 1;
}
void host_size(u32 *w, u32 *h) { w2c_port_window_size(NULL, g_ev + 32, g_ev + 36); *w = L32(g_ev + 32); *h = L32(g_ev + 36); }
int host_event(u32 *m, u32 *w, u32 *l) { if (!g_open || !w2c_port_poll_event(NULL, g_ev)) return 0; *m = L32(g_ev); *w = L32(g_ev + 4); *l = L32(g_ev + 8); return 1; }
void host_stay(int on) { xr_stay = on; }
void host_menu(int on) { if (!on != !xr_menu) host_log("[xr] menu %s\n", on ? "open" : "closed"); xr_menu = on; }
u32 host_key(u32 vk) { return g_open ? w2c_port_key_state(NULL, vk) : 0; }
/* rows of 0xXXRRGGBB from src on, stride bytes to the next one, may be negative */
void host_show(u32 src, u32 w, u32 h, i32 stride, const i32 dst[4])
{
    win_leave();
    w2c_port_present(NULL, src, w, h, (u32)stride, (u32)dst[0], (u32)dst[1], (u32)dst[2], (u32)dst[3]);
    win_enter();
}

/* ---------------------------------------------------------------- xinput1_4 */
static int pad_there(u32 at) { return w2c_port_pad_read(NULL, 0, at) != 0; }
static u32 pad_state(u32 to)               /* w2c_port_pad_read's answer: there, buttons, triggers, sticks */
{
    static u8 was[20]; static u32 n;
    if (!pad_there(g_ev + 40)) return 1167;
    if (memcmp(AT(g_ev + 40), was, 20)) { memcpy(was, AT(g_ev + 40), 20); ++n; }
    S32(to, n); S16(to + 4, L32(g_ev + 44)); S16(to + 6, L16(g_ev + 48)); S64(to + 8, L64(g_ev + 52));
    return 0;
}
static pthread_mutex_t g_pad_lock = PTHREAD_MUTEX_INITIALIZER;     /* asked by more than one of the program's threads */
W(XInputGetState, 2) { if (!g_open || a[0]) return 1167; pthread_mutex_lock(&g_pad_lock); const u32 r = pad_state(a[1]); pthread_mutex_unlock(&g_pad_lock); return r; }
W(XInputGetCapabilities, 3) { if (!g_open || a[0]) return 1167; pthread_mutex_lock(&g_pad_lock); const int there = pad_there(g_ev + 40); pthread_mutex_unlock(&g_pad_lock); if (!there) return 1167; memset(AT(a[2]), 0, 20); S8(a[2], 1); S8(a[2] + 1, 1); S16(a[2] + 4, 0xF3FF); memset(AT(a[2] + 6), 0xFF, 14); return 0; }
W(XInputSetState, 2) { return a[0] ? 1167 : 0; }       /* the game never shakes a gamepad; the shaking comes from what happens in it (vr_game.c) */
W(XInputGetBatteryInformation, 3) { return 1167; }

/* ---------------------------------------------------------------- winmm: sound */
static struct { u32 h; u64 end; } g_wave[64]; static u32 g_wave_in, g_wave_out; static u64 g_wave_sent; static int g_wave_open;
static pthread_mutex_t g_wave_lock = PTHREAD_MUTEX_INITIALIZER;
static void wave_back(u32 h) { S32(h + 16, (L32(h + 16) & ~0x10u) | 1); }              /* dwFlags: WHDR_INQUEUE off, WHDR_DONE on */
static void *wave_main(void *x)                                                        /* the program looks at the flag without asking anybody */
{
    for (;; host_sleep_ns(2000000)) {
        pthread_mutex_lock(&g_wave_lock);
        const u64 at = g_wave_open ? w2c_port_audio_played(NULL) : 0;
        while (g_wave_open && g_wave_in != g_wave_out && g_wave[g_wave_out & 63].end <= at) wave_back(g_wave[g_wave_out++ & 63].h);
        pthread_mutex_unlock(&g_wave_lock);
    }
    return x;
}
W(waveOutGetNumDevs, 0) { return host_on(); }
W(waveOutOpen, 6)
{
    static pthread_t t;
    if (!host_on()) return 2;
    if (L16(a[2]) != 1 || L16(a[2] + 14) != 16) return 32;
    if (a[5] & 1) return 0;
    if (g_wave_open) return 4;
    if (a[5] >> 16 & 7) fprintf(stderr, "[win] waveOutOpen wants to be called back (%x): not done\n", a[5]);
    if (!w2c_port_audio_open(NULL, L32(a[2] + 4), L16(a[2] + 2))) return 6;
    pthread_mutex_lock(&g_wave_lock); g_wave_in = g_wave_out = 0; g_wave_sent = 0; g_wave_open = 1; pthread_mutex_unlock(&g_wave_lock);
    if (!t) pthread_create(&t, NULL, wave_main, NULL);
    if (a[0]) S32(a[0], 0x90001);
    return 0;
}
W(waveOutPrepareHeader, 3) { S32(a[1] + 16, L32(a[1] + 16) | 2); return 0; }
W(waveOutUnprepareHeader, 3) { if (L32(a[1] + 16) & 0x10) return 33; S32(a[1] + 16, L32(a[1] + 16) & ~2u); return 0; }
W(waveOutWrite, 3)
{
    if (!g_wave_open) return 5;
    pthread_mutex_lock(&g_wave_lock);
    const int room = g_wave_in - g_wave_out < 64;
    if (room) {
        const u32 h = a[1], n = L32(h + 4);
        S32(h + 16, (L32(h + 16) & ~1u) | 0x10);
        w2c_port_audio_write(NULL, L32(h), n);
        g_wave_sent += n; g_wave[g_wave_in & 63].h = h; g_wave[g_wave_in++ & 63].end = g_wave_sent;
    }
    pthread_mutex_unlock(&g_wave_lock);
    return room ? 0 : 7;
}
W(waveOutReset, 1) { pthread_mutex_lock(&g_wave_lock); while (g_wave_in != g_wave_out) wave_back(g_wave[g_wave_out++ & 63].h); pthread_mutex_unlock(&g_wave_lock); return 0; }
W(waveOutClose, 1) { if (g_wave_in != g_wave_out) return 33; pthread_mutex_lock(&g_wave_lock); if (g_wave_open) w2c_port_audio_close(NULL); g_wave_open = 0; pthread_mutex_unlock(&g_wave_lock); return 0; }

/* ---------------------------------------------------------------- winmm: the microphone, for voice chat. Open only while the program has it open. */
static SDL_AudioDeviceID g_mic; static u32 g_mic_q[64], g_mic_in, g_mic_out; static int g_mic_on;
static pthread_mutex_t g_mic_lock = PTHREAD_MUTEX_INITIALIZER;
static void mic_in(void *x, Uint8 *s, int n)                                           /* fills the program's buffers in their order; what has no buffer is lost, as in Windows */
{
    (void)x; pthread_mutex_lock(&g_mic_lock);
    while (n > 0 && g_mic_on && g_mic_in != g_mic_out) {
        const u32 h = g_mic_q[g_mic_out & 63], have = L32(h + 8), room = L32(h + 4) - have, k = (u32)n < room ? (u32)n : room;
        memcpy(AT(L32(h) + have), s, k); s += k; n -= (int)k; S32(h + 8, have + k);
        if (k == room) { wave_back(h); ++g_mic_out; }
    }
    pthread_mutex_unlock(&g_mic_lock);
}
static int mics(void) { static int up; if (!up) up = SDL_InitSubSystem(SDL_INIT_AUDIO) ? -1 : 1; const int n = up > 0 ? SDL_GetNumAudioDevices(1) : 0; return n > 0 ? n : 0; }
W(waveInGetNumDevs, 0) { return (u32)mics(); }
W(waveInGetDevCapsA, 3)
{
    const int n = mics(); const char *s = (int)a[0] >= 0 && (int)a[0] < n ? SDL_GetAudioDeviceName((int)a[0], 1) : a[0] == ~0u && n ? "Default" : NULL;
    if (!s) return 2;
    if (a[2] < 48) return 11;
    memset(AT(a[1]), 0, 48); snprintf(STR(a[1] + 8), 32, "%s", s); S32(a[1] + 40, 0xFFFFF); S16(a[1] + 44, 1);
    return 0;
}
W(waveInOpen, 6)
{
    const int n = mics();
    if (a[1] != ~0u && a[1] >= (u32)n) return 2;
    if (L16(a[2]) != 1 || L16(a[2] + 14) != 16) return 32;
    if (a[5] & 1) return 0;
    if (g_mic) return 4;
    if (a[5] >> 16 & 7) fprintf(stderr, "[win] waveInOpen wants to be called back (%x): not done\n", a[5]);
    const SDL_AudioSpec want = {.freq = (int)L32(a[2] + 4), .format = AUDIO_S16LSB, .channels = (Uint8)L16(a[2] + 2), .samples = 256, .callback = mic_in};
    g_mic_in = g_mic_out = 0; g_mic_on = 0;
    win_leave(); const SDL_AudioDeviceID d = SDL_OpenAudioDevice(a[1] == ~0u ? NULL : SDL_GetAudioDeviceName((int)a[1], 1), 1, &want, NULL, 0); win_enter();
    if (!d) { fprintf(stderr, "[win] microphone: %s\n", SDL_GetError()); return 2; }
    g_mic = d; if (a[0]) S32(a[0], 0x90002);
    return 0;
}
W(waveInPrepareHeader, 3) { S32(a[1] + 16, L32(a[1] + 16) | 2); return 0; }
W(waveInUnprepareHeader, 3) { if (L32(a[1] + 16) & 0x10) return 33; S32(a[1] + 16, L32(a[1] + 16) & ~2u); return 0; }
W(waveInAddBuffer, 3)
{
    if (!g_mic) return 5;
    pthread_mutex_lock(&g_mic_lock);
    const int room = g_mic_in - g_mic_out < 64;
    if (room) { S32(a[1] + 8, 0); S32(a[1] + 16, (L32(a[1] + 16) & ~1u) | 0x10); g_mic_q[g_mic_in++ & 63] = a[1]; }
    pthread_mutex_unlock(&g_mic_lock);
    return room ? 0 : 7;
}
static u32 mic_run(int on, int all)
{
    if (!g_mic) return 5;
    pthread_mutex_lock(&g_mic_lock); g_mic_on = on;
    while (!on && g_mic_in != g_mic_out && (all || L32(g_mic_q[g_mic_out & 63] + 8))) wave_back(g_mic_q[g_mic_out++ & 63]);      /* stopping gives the one half full back, a reset all of them */
    pthread_mutex_unlock(&g_mic_lock);
    SDL_PauseAudioDevice(g_mic, !on);
    return 0;
}
W(waveInStart, 1) { return mic_run(1, 0); }
W(waveInStop, 1) { return mic_run(0, 0); }
W(waveInReset, 1) { return mic_run(0, 1); }
W(waveInClose, 1) { if (!g_mic) return 5; if (g_mic_in != g_mic_out) return 33; win_leave(); SDL_CloseAudioDevice(g_mic); win_enter(); g_mic = 0; return 0; }

/* ---------------------------------------------------------------- dwmapi: when the headset takes a picture */
W(DwmGetCompositionTimingInfo, 2)
{
    int64_t last, period; int waiting;
    if (!host_on() || !xr_refresh(&last, &period, &waiting) || period <= 0) return 0x80004005u;
    const u32 t = a[1];                                 /* DWM_TIMING_INFO, packed */
    memset(AT(t + 4), 0, 36);
    S32(t + 4, 1000000000000ull / (u64)period); S32(t + 8, 1000);
    S64(t + 12, (u64)(period + 50) / 100);
    S32(t + 20, L32(t + 4)); S32(t + 24, 1000);
    S64(t + 28, win_ticks((u64)last));
    return 0;
}
