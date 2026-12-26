/* port/x86/quest/link.h -- between the panel (panel.c, in the app) and the launcher (launcher/Screen.cs, a program beside it): the file run/screen, seen by both as memory */
#ifndef QUEST_LINK_H
#define QUEST_LINK_H
#include <stdatomic.h>
#include <stdint.h>
enum { LINK_W = 1440, LINK_H = 1080, LINK_PICTURES = 4096, LINK_SIZE = LINK_PICTURES + 2 * LINK_W * LINK_H * 4, LINK_EVENTS = 64 };
typedef struct {
    _Atomic uint32_t front, serial, taken;      /* which of the two pictures (0xXXRRGGBB) is whole, its number, the number the panel has copied: only then the next is drawn */
    _Atomic uint32_t in, out;                   /* events ever written and read */
    uint32_t pad[3];
    struct { uint32_t message, w, l, none; } event[LINK_EVENTS];        /* as in Windows: xr.c, xr_event */
} Link;
#endif
