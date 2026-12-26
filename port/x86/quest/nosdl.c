/* port/x86/quest/nosdl.c -- the rest of SDL that winlibs.c uses. SDL itself links libandroid.so, and that does not load in a program beside the app (the launcher's .NET) */
#include <SDL.h>
SDL_bool SDL_SetHint(const char *name, const char *value) { (void)name; (void)value; return SDL_TRUE; }
int SDL_InitSubSystem(Uint32 flags) { (void)flags; return 0; }
int SDL_SetError(const char *fmt, ...) { (void)fmt; return -1; }
void SDL_MixAudioFormat(Uint8 *to, const Uint8 *from, SDL_AudioFormat format, Uint32 n, int volume)
{
    (void)format;                            /* winlibs.c opens 16 bit only */
    Sint16 *const t = (Sint16 *)to;
    const Sint16 *const f = (const Sint16 *)from;
    for (Uint32 i = 0; i < n / 2; ++i) { const int v = t[i] + f[i] * volume / SDL_MIX_MAXVOLUME; t[i] = (Sint16)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
}
