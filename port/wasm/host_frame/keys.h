/* port/wasm/host_frame/keys.h -- a keyboard to point at, for what the PC version has on keys: photo mode, chat, names, save states, ... */
#ifndef HOST_FRAME_KEYS_H
#define HOST_FRAME_KEYS_H
#include <stdint.h>
enum { KEYS_W = 1024, KEYS_H = 520 };                       /* its picture */
void keys_draw(uint32_t *px, int shift, int down);          /* 0xAARRGGBB; down: the key that is pressed, or -1 */
void keys_text(uint32_t *px, int wide, int x, int y, int dot, const char *s, uint32_t colour);       /* letters of 5 x 8 points, dot pixels each, into any picture */
int keys_at(int x, int y);                                  /* the key there, or -1 */
int keys_vk(int key);                                       /* its Windows number; KEYS_CLOSE puts the keyboard away */
int keys_named(const char *name);                           /* the key with this word on it, or -1 */
enum { KEYS_CLOSE = -2, KEYS_SHIFT = 0x10, KEYS_CTRL = 0x100, KEYS_VIEW = 0x200 };       /* KEYS_VIEW + 0..3: how a level is seen */
extern char keys_say[4][16];
#endif
