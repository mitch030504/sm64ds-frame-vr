/* port/wasm/host_common/testaid.h -- unattended runs: see testaid.c. */
#ifndef PORT_WASM_TESTAID_H
#define PORT_WASM_TESTAID_H

#include <stdint.h>

void aid_init(void);
uint32_t aid_shown(void);
int aid_over(void);                       /* SM64_HOST_FRAMES pictures have been shown (the game itself is told with a WM_CLOSE) */
/* 1 once when the script asks for another window size */
int aid_window(int *w, int *h);
/* Will the picture that comes now be saved? A host that has no copy of it at hand only
   has to make one then. */
int aid_wants(void);
/* A picture is going out: rows top-down, one native 0xXXRRGGBB word a pixel, pitch in bytes
   (px may be NULL if aid_wants() said no). Returns the microseconds waited (SM64_HOST_DISPLAY). */
uint32_t aid_present(const uint32_t *px, int w, int h, int pitch);
int aid_poll(uint32_t *msg, uint32_t *wp, uint32_t *lp);
int aid_key(int vk);
/* pad: 0 or 1 */
int aid_pad(int pad, uint32_t *buttons, int16_t *lx, int16_t *ly);
/* the generic code a window message carries for VK_LSHIFT, VK_RCONTROL, ... */
int aid_vk_msg(int vk);

#endif
