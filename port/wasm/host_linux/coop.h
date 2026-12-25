/* port/wasm/host_linux/coop.h -- two players on one screen: see coop.c. */
#ifndef PORT_WASM_COOP_H
#define PORT_WASM_COOP_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int connected;
    uint32_t buttons;        /* XInput's bits */
    uint8_t lt, rt;
    int16_t lx, ly, rx, ry;  /* +y up */
} CoopPad;

extern int g_coop;           /* 0: one player; 1: this is player 1 of two; 2: this is player 2's process */

/* ---- devices -> players (port_sdl.c tells what is pressed, coop.c who gets it) */
void coop_devices(const CoopPad pad[2], const uint8_t keys[256]);   /* player 1's process, often */
void coop_pad(CoopPad *out);                                        /* this process's player */
int coop_key(int vk);

/* ---- player 1's side */
void coop_half(int win_w, int win_h);             /* the size of one half */
void coop_event_for_p2(uint32_t msg, uint32_t wp, uint32_t lp);
/* Player 2's newest picture, or NULL if there is no new one. coop_picture_done() gives it back. */
const uint32_t *coop_picture(int *w, int *h, int dst[4]);
void coop_picture_done(void);
void coop_mix(int16_t *pcm, uint32_t bytes);      /* adds player 2's sound */

/* ---- player 2's side */
uint32_t coop_present(const uint8_t *row0, int64_t stride, int w, int h, const int dst[4]);   /* us waited */
void coop_window(int *w, int *h);
int coop_event(uint32_t *msg, uint32_t *wp, uint32_t *lp);
void coop_audio_write(const void *pcm, uint32_t bytes);
uint64_t coop_audio_played(void);
/* player 2 has settings of its own: the name to use instead, or NULL (wasi.c asks) */
const char *coop_path(const char *path, char *buf, size_t cap);

/* main.c: player 2's process has none of the threads */
void workers_forget(void);
/* port_sdl.c: the split began or ended; bytes of sound handed over so far */
void port_sdl_split(int on);
uint64_t port_sdl_audio_written(void);

#endif
