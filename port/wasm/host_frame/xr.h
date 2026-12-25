/* port/wasm/host_frame/xr.h -- the headset: what port_frame.c and host_linux/port_sdl.c need of xr.c. */
#ifndef HOST_FRAME_XR_H
#define HOST_FRAME_XR_H
#include <stdint.h>

#include "coop.h"

/* Called by whichever of the module's imports comes first. 1: a headset shows the game (its Vulkan device is
   gx_vk.h's), 0: there is none, or SM64_HOST_XR=0. */
int xr_start(void);
int xr_on(void);
void xr_stop(void);

void xr_window(int *w, int *h);                     /* the floating screen, in the module's window pixels */
/* The newest picture, shown until the next one: 0xXXRRGGBB rows, stride in bytes, in dst (x, y, w, h) of the window. */
void xr_picture(const uint8_t *row0, int64_t stride, int w, int h, const int dst[4]);
int xr_overlay(const uint32_t *const *row, int w, int h, unsigned serial);  /* the 2D over a level's picture, its rows or NULL: 0xFFRRGGBB, 0 where there is none. Goes up with the picture of that number; 0: not taken */
void xr_overlay_at(const int32_t dst[4]);           /* where in the window it goes */
uint32_t host_presented(void);                      /* port_sdl.c: after every picture; the microseconds waited */
int xr_refresh(int64_t *last, int64_t *period, int *waiting);   /* when it took a picture last (host_clock_ns), how often it does, how many wait; 0: not known yet */
extern int xr_stay;                                 /* others play along: the game is not to stand still when it can't be seen */
extern int xr_menu;                                 /* a menu with things to click is open over a level: the trigger clicks */
void xr_shake(float strength, float seconds);         /* both controllers, 0 to 1; a stronger one that still waits stays */
int xr_away(void);                                  /* the player can't see the game: headset off, dashboard open */

int xr_event(uint32_t *msg, uint32_t *wp, uint32_t *lp);   /* window messages: the pen, closing */
int xr_pen(void);                                   /* the pen is down */
int xr_pad(CoopPad *out);                           /* the two controllers as one pad; 0 if they are not on */
#endif
