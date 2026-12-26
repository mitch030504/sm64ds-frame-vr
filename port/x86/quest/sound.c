/* port/x86/quest/sound.c -- what the game uses of SDL's sound, on Android's AAudio: one device to play (1), what is queued or what a callback gives, and one microphone that calls back (2). 16 bit only, which is all the game has. */
#include "sound.h"
#include <SDL.h>
#include <aaudio/AAudio.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { RING = 1 << 18 };                     /* 1.4 s of stereo at 48 kHz; the game keeps far less waiting */
static struct Dev { AAudioStream *s; SDL_AudioSpec want; int on, lost; } g_dev[3];
static unsigned char g_ring[RING];
static unsigned g_in, g_out;                 /* bytes ever written and taken */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static aaudio_data_callback_result_t data(AAudioStream *s, void *x, void *to, int32_t frames)
{
    (void)s;
    struct Dev *const d = x;
    const unsigned n = (unsigned)frames * d->want.channels * 2;
    if (d == &g_dev[2]) { d->want.callback(d->want.userdata, to, (int)n); return AAUDIO_CALLBACK_RESULT_CONTINUE; }
    pthread_mutex_lock(&g_lock);
    if (d->want.callback) { d->want.callback(d->want.userdata, to, (int)n); pthread_mutex_unlock(&g_lock); return AAUDIO_CALLBACK_RESULT_CONTINUE; }
    const unsigned have = g_in - g_out < n ? g_in - g_out : n, at = g_out % RING, first = have < RING - at ? have : RING - at;
    memcpy(to, g_ring + at, first); memcpy((unsigned char *)to + first, g_ring, have - first);
    g_out += have;
    pthread_mutex_unlock(&g_lock);
    memset((unsigned char *)to + have, 0, n - have);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}
static void lost(AAudioStream *s, void *x, aaudio_result_t e) { (void)s; (void)e; ((struct Dev *)x)->lost = 1; }        /* another speaker: made anew with the next use, not from in here */

static int make(struct Dev *d)
{
    AAudioStreamBuilder *b;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return SDL_SetError("no AAudio");
    AAudioStreamBuilder_setDirection(b, d == &g_dev[2] ? AAUDIO_DIRECTION_INPUT : AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setSampleRate(b, d->want.freq);
    AAudioStreamBuilder_setChannelCount(b, d->want.channels);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setDataCallback(b, data, d);
    AAudioStreamBuilder_setErrorCallback(b, lost, d);
    const aaudio_result_t r = AAudioStreamBuilder_openStream(b, &d->s);
    AAudioStreamBuilder_delete(b);
    d->lost = 0;
    if (r != AAUDIO_OK) { d->s = NULL; return SDL_SetError("%s", AAudio_convertResultToText(r)); }
    if (AAudioStream_getSampleRate(d->s) != d->want.freq || AAudioStream_getChannelCount(d->s) != d->want.channels || AAudioStream_getFormat(d->s) != AAUDIO_FORMAT_PCM_I16) {
        AAudioStream_close(d->s); d->s = NULL;
        return SDL_SetError("the sound device wants another format");
    }
    if (d->on) AAudioStream_requestStart(d->s);
    return 0;
}
/* the microphone, once the player has said yes: a device that hears nothing until then */
__attribute__((weak)) int xr_may_hear(int ask);
static pthread_mutex_t g_mic = PTHREAD_MUTEX_INITIALIZER;
static int g_ask;                            /* which opening the question is for */
static void *hear(void *x)
{
    for (int i = 0; i < 240 && !xr_may_hear(!i); ++i) usleep(500000);
    pthread_mutex_lock(&g_mic);
    if (g_ask == (int)(intptr_t)x && xr_may_hear(0) && !g_dev[2].s) make(&g_dev[2]);
    pthread_mutex_unlock(&g_mic);
    return NULL;
}
static int make_mic(struct Dev *d)
{
    pthread_t t;
    if (xr_may_hear && xr_may_hear(0)) return make(d);
    if (!xr_may_hear || pthread_create(&t, NULL, hear, (void *)(intptr_t)++g_ask)) return SDL_SetError("no microphone");
    pthread_detach(t);
    return 0;
}
static struct Dev *dev(SDL_AudioDeviceID i)
{
    struct Dev *const d = i == 1 || i == 2 ? &g_dev[i] : NULL;
    if (d && d->lost) { if (d->s) AAudioStream_close(d->s); d->s = NULL; make(d); }
    return d;
}

SDL_AudioDeviceID SDL_OpenAudioDevice(const char *name, int capture, const SDL_AudioSpec *want, SDL_AudioSpec *have, int allow)
{
    (void)name; (void)allow;
    struct Dev *const d = &g_dev[capture ? 2 : 1];
    if (want->format != AUDIO_S16LSB || (capture && !want->callback)) { SDL_SetError("16 bit only"); return 0; }
    if (d->s) { SDL_SetError("open already"); return 0; }
    d->want = *want; d->on = 0;
    if (!capture) g_in = g_out = 0;
    if (capture ? make_mic(d) : make(d)) return 0;
    if (have) *have = *want;
    return capture ? 2 : 1;
}
void SDL_CloseAudioDevice(SDL_AudioDeviceID i) { pthread_mutex_lock(&g_mic); if (i == 2) ++g_ask; struct Dev *const d = i == 1 || i == 2 ? &g_dev[i] : NULL; if (d && d->s) AAudioStream_close(d->s); if (d) { d->s = NULL; d->lost = 0; } pthread_mutex_unlock(&g_mic); }
void SDL_PauseAudioDevice(SDL_AudioDeviceID i, int off)
{
    struct Dev *const d = dev(i);
    if (!d || d->on == !off) return;
    d->on = !off;
    if (d->s) (off ? AAudioStream_requestStop : AAudioStream_requestStart)(d->s);        /* requestPause is for playing only */
}
int SDL_QueueAudio(SDL_AudioDeviceID i, const void *p, Uint32 n)
{
    if (i != 1 || !dev(i)) return -1;
    pthread_mutex_lock(&g_lock);
    const int room = RING - (g_in - g_out) >= n;
    if (room) { const unsigned at = g_in % RING, first = n < RING - at ? n : RING - at; memcpy(g_ring + at, p, first); memcpy(g_ring, (const char *)p + first, n - first); g_in += n; }
    pthread_mutex_unlock(&g_lock);
    return room ? 0 : -1;
}
Uint32 SDL_GetQueuedAudioSize(SDL_AudioDeviceID i) { if (i != 1 || !dev(i)) return 0; pthread_mutex_lock(&g_lock); const unsigned n = g_in - g_out; pthread_mutex_unlock(&g_lock); return n; }
void SDL_LockAudioDevice(SDL_AudioDeviceID i) { if (i == 1) pthread_mutex_lock(&g_lock); }
void SDL_UnlockAudioDevice(SDL_AudioDeviceID i) { if (i == 1) pthread_mutex_unlock(&g_lock); }
int SDL_GetNumAudioDevices(int capture) { (void)capture; return 1; }
const char *SDL_GetAudioDeviceName(int i, int capture) { return i ? NULL : capture ? "Headset microphone" : "Headset"; }
