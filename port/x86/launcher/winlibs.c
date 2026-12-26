// winlibs.c: the few Windows functions Tango's launcher still needs on Linux. One library under several names (crypt32.dll, winmm.dll, ...):
// .NET opens a library by the name the launcher asks for, next to the launcher.
//   cc -shared -fPIC -O2 winlibs.c -o crypt32.dll $(pkg-config --cflags --libs sdl2)
#include <SDL.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---- the sign-in it remembers. Windows locks this with the user's password; here the file is readable by its owner only (start.sh sets umask 077). */
typedef struct { int32_t n; uint8_t *p; } Blob;
static int blob_copy(const Blob *in, Blob *out) { out->n = in->n; out->p = malloc((size_t)in->n + 1); if (!out->p) return 0; memcpy(out->p, in->p, (size_t)in->n); return 1; }
int CryptProtectData(const Blob *in, const void *what, const Blob *salt, void *r, void *prompt, int flags, Blob *out) { (void)what; (void)salt; (void)r; (void)prompt; (void)flags; return blob_copy(in, out); }
int CryptUnprotectData(const Blob *in, void *what, const Blob *salt, void *r, void *prompt, int flags, Blob *out) { (void)what; (void)salt; (void)r; (void)prompt; (void)flags; return blob_copy(in, out); }
void *LocalFree(void *p) { free(p); return NULL; }

/* ---- the controller */
typedef struct { uint32_t packet; uint16_t buttons; uint8_t lt, rt; int16_t lx, ly, rx, ry; } XState;
uint32_t XInputGetState(uint32_t i, XState *s)
{
    static SDL_GameController *c;
    static int up;
    memset(s, 0, sizeof *s);
    if (i) return 1167;                                                      /* not connected */
    static int pads = -2;                                                    /* on its screen in the headset: what screen.c says of the two controllers */
    if (pads == -2) { char at[256]; const char *d = getenv("SM64DS_SCREEN"); snprintf(at, sizeof at, "%s/pad", d ? d : ""); pads = d && *d == '/' ? open(at, O_RDONLY) : -1; }
    if (pads >= 0) return pread(pads, s, sizeof *s, 0) == sizeof *s ? 0 : 1167;
#ifdef __ANDROID__
    return 1167;                                                             /* SDL's gamepads want its Java there */
#endif
    if (!up) { SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "0"); SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1"); up = SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) ? -1 : 1; }
    if (up < 0) return 1167;
    SDL_GameControllerUpdate();
    if (c && !SDL_GameControllerGetAttached(c)) { SDL_GameControllerClose(c); c = NULL; }
    for (int k = 0; !c && k < SDL_NumJoysticks(); ++k) if (SDL_IsGameController(k)) c = SDL_GameControllerOpen(k);
    if (!c) return 1167;
    static const struct { SDL_GameControllerButton b; uint16_t x; } map[] = {
        {SDL_CONTROLLER_BUTTON_DPAD_UP, 1}, {SDL_CONTROLLER_BUTTON_DPAD_DOWN, 2}, {SDL_CONTROLLER_BUTTON_DPAD_LEFT, 4}, {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, 8},
        {SDL_CONTROLLER_BUTTON_START, 0x10}, {SDL_CONTROLLER_BUTTON_BACK, 0x20}, {SDL_CONTROLLER_BUTTON_LEFTSTICK, 0x40}, {SDL_CONTROLLER_BUTTON_RIGHTSTICK, 0x80},
        {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, 0x100}, {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, 0x200}, {SDL_CONTROLLER_BUTTON_A, 0x1000}, {SDL_CONTROLLER_BUTTON_B, 0x2000},
        {SDL_CONTROLLER_BUTTON_X, 0x4000}, {SDL_CONTROLLER_BUTTON_Y, 0x8000}};
    for (size_t k = 0; k < sizeof map / sizeof *map; ++k) if (SDL_GameControllerGetButton(c, map[k].b)) s->buttons |= map[k].x;
#define AXIS(a) SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_##a)
    s->lt = (uint8_t)(AXIS(TRIGGERLEFT) >> 7); s->rt = (uint8_t)(AXIS(TRIGGERRIGHT) >> 7);
    s->lx = AXIS(LEFTX); s->ly = (int16_t)~AXIS(LEFTY); s->rx = AXIS(RIGHTX); s->ry = (int16_t)~AXIS(RIGHTY);
    s->packet = SDL_GetTicks();
    return 0;
}

/* ---- its music: one buffer at a time, looped as often as the header says */
typedef struct { uint16_t tag, ch; uint32_t rate, bps; uint16_t align, bits, extra; } __attribute__((packed)) Format;
typedef struct { uint8_t *p; uint32_t n, used; uint64_t user; uint32_t flags, loops; void *next; uint64_t r; } Header;
typedef struct Wave { SDL_AudioDeviceID dev; SDL_AudioFormat fmt; Header *h; uint32_t at, loops; int l, align; uint64_t played; } Wave;
static void feed(void *u, Uint8 *out, int n)
{
    Wave *w = u;
    memset(out, 0, (size_t)n);
    while (n && w->h) {
        uint32_t k = w->h->n - w->at;
        if (k > (uint32_t)n) k = (uint32_t)n;
        SDL_MixAudioFormat(out, w->h->p + w->at, w->fmt, k, w->l);
        out += k; n -= (int)k; w->at += k; w->played += k;
        if (w->at < w->h->n) continue;
        w->at = 0;
        if (w->loops != UINT32_MAX && (!w->loops || !--w->loops)) { Header *h = w->h; w->h = h->next; w->loops = w->h ? w->h->loops : 0; h->flags = (h->flags | 1) & ~16u; }
    }
}
int waveOutOpen(Wave **o, uint32_t dev, const Format *f, void *cb, void *inst, uint32_t flags)
{
    (void)dev; (void)cb; (void)inst; (void)flags;
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    if (f->bits != 16 || SDL_InitSubSystem(SDL_INIT_AUDIO)) return 6;
    Wave *w = calloc(1, sizeof *w);
    SDL_AudioSpec s = {.freq = (int)f->rate, .format = AUDIO_S16LSB, .channels = (Uint8)f->ch, .samples = 2048, .callback = feed, .userdata = w};
    w->fmt = s.format; w->align = f->align; w->l = SDL_MIX_MAXVOLUME;
    if (!(w->dev = SDL_OpenAudioDevice(NULL, 0, &s, NULL, 0))) { free(w); return 6; }
    SDL_PauseAudioDevice(w->dev, 0);
    *o = w;
    return 0;
}
int waveOutPrepareHeader(Wave *w, Header *h, uint32_t n) { (void)w; (void)n; h->flags |= 2; return 0; }
int waveOutUnprepareHeader(Wave *w, Header *h, uint32_t n) { (void)w; (void)n; h->flags &= ~2u; return 0; }
int waveOutWrite(Wave *w, Header *h, uint32_t n)
{
    (void)n;
    SDL_LockAudioDevice(w->dev);
    h->next = NULL; h->flags = (h->flags & ~1u) | 16;
    if (!w->h) { w->h = h; w->at = 0; w->loops = h->flags & 4 ? h->loops : 0; }
    else { Header *e = w->h; while (e->next) e = e->next; e->next = h; }
    SDL_UnlockAudioDevice(w->dev);
    return 0;
}
int waveOutPause(Wave *w) { SDL_PauseAudioDevice(w->dev, 1); return 0; }
int waveOutRestart(Wave *w) { SDL_PauseAudioDevice(w->dev, 0); return 0; }
int waveOutReset(Wave *w)
{
    SDL_LockAudioDevice(w->dev);
    for (Header *h = w->h; h; h = h->next) h->flags = (h->flags | 1) & ~16u;
    w->h = NULL; w->played = 0;
    SDL_UnlockAudioDevice(w->dev);
    return 0;
}
int waveOutClose(Wave *w) { SDL_CloseAudioDevice(w->dev); free(w); return 0; }
int waveOutSetVolume(Wave *w, uint32_t v) { w->l = (int)((v & 0xFFFF) * SDL_MIX_MAXVOLUME / 0xFFFF); return 0; }
/* MMTIME: which kind, then the count: 2 = samples, 4 = bytes */
int waveOutGetPosition(Wave *w, uint32_t *t, uint32_t n) { (void)n; if (t[0] != 2) t[0] = 4; t[1] = (uint32_t)(t[0] == 2 ? w->played / w->align : w->played); return 0; }
