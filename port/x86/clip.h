/* port/x86/clip.h */
#ifndef CLIP_H
#define CLIP_H
void clip_put(const char *s);
int clip_get(char *to, int room);                        /* 0: nothing there that is text */
#endif
