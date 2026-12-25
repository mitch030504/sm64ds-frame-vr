/* bleed.h: a texture made ready for a filter. Test: cc -DTEST -O2 -x c bleed.h && ./a.out */
#ifndef BLEED_H
#define BLEED_H
#include <stdint.h>
#include <stdlib.h>
/* A see-through texel's colour is never shown, but a filter mixes it in: give it that of its neighbours, four texels far. */
static void bleed(uint32_t *px, uint32_t w, uint32_t h)
{
    const size_t all = (size_t)w * h;
    uint8_t clear = 0;
    for (size_t i = 0; i < all; ++i) clear |= px[i] >> 24 == 0;
    if (!clear) return;
    uint8_t *known = malloc(all + 2 * (size_t)w + 2), *near = known + all, *any = near + w + 1;     /* any[-1] and any[w]: around the edge */
    for (size_t i = 0; i < all; ++i) known[i] = px[i] >> 24 != 0;
    for (int round = 0; round < 4; ++round) {
        for (uint32_t y = 0; y < h; ++y) {
            const uint8_t *a = known + (size_t)((y + h - 1) % h) * w, *b = known + (size_t)y * w, *c = known + (size_t)((y + 1) % h) * w;
            uint8_t some = 0;
            for (uint32_t x = 0; x < w; ++x) any[x] = (a[x] | b[x] | c[x]) & 1;
            any[-1] = any[w - 1]; any[w] = any[0];
            for (uint32_t x = 0; x < w; ++x) some |= near[x] = (any[(int)x - 1] | any[x] | any[x + 1]) & (b[x] == 0);
            for (uint32_t x = 0; some && x < w; ++x) {
                if (!near[x]) continue;
                static const int dx[8] = {-1, 1, 0, 0, -1, 1, -1, 1}, dy[8] = {0, 0, -1, 1, -1, -1, 1, 1};
                uint32_t sum[3] = {0}, n = 0;
                for (int k = 0; k < 8; ++k) {
                    const size_t q = (size_t)((y + (uint32_t)dy[k] + h) % h) * w + (x + (uint32_t)dx[k] + w) % w;
                    if (known[q] != 1) continue;
                    for (int v = 0; v < 3; ++v) sum[v] += px[q] >> (8 * v) & 255;
                    ++n;
                }
                px[(size_t)y * w + x] = sum[0] / n | sum[1] / n << 8 | sum[2] / n << 16;
                known[(size_t)y * w + x] = 2;     /* counts from the next round on */
            }
        }
        for (size_t i = 0; i < all; ++i) known[i] = known[i] != 0;
    }
    free(known);
}

#ifdef TEST                                    /* the same as the plain way of doing it */
#include <assert.h>
#include <stdio.h>
#include <string.h>
static void slow(uint32_t *px, uint32_t w, uint32_t h)
{
    uint8_t *known = malloc((size_t)w * h);
    int left = 0;
    for (uint32_t i = 0; i < w * h; ++i) left |= !(known[i] = px[i] >> 24 != 0);
    for (int round = 0; left && round < 4; ++round) {
        left = 0;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                uint32_t sum[3] = {0}, n = 0, at = y * w + x;
                if (known[at]) continue;
                for (int k = 0; k < 8; ++k) {
                    static const int dx[8] = {-1, 1, 0, 0, -1, 1, -1, 1}, dy[8] = {0, 0, -1, 1, -1, -1, 1, 1};
                    uint32_t q = ((y + (uint32_t)dy[k] + h) % h) * w + (x + (uint32_t)dx[k] + w) % w;
                    if (known[q] != 1) continue;
                    for (int c = 0; c < 3; ++c) sum[c] += px[q] >> (8 * c) & 255;
                    ++n;
                }
                if (!n) { left = 1; continue; }
                px[at] = sum[0] / n | sum[1] / n << 8 | sum[2] / n << 16;
                known[at] = 2;     /* counts from the next round on */
            }
        for (uint32_t i = 0; i < w * h; ++i) known[i] = known[i] != 0;
    }
    free(known);
}
int main(void)
{
    enum { N = 80 * 80 };
    static uint32_t a[N], b[N];
    for (int t = 0; t < 3000; ++t) {
        const uint32_t w = 1 + (uint32_t)rand() % 80, h = 1 + (uint32_t)rand() % 80; const int full = rand() % 101;
        for (uint32_t i = 0; i < w * h; ++i) a[i] = b[i] = ((uint32_t)rand() & 0xFFFFFF) | (rand() % 100 < full ? (uint32_t)(1 + rand() % 255) << 24 : 0);
        bleed(a, w, h); slow(b, w, h);
        assert(!memcmp(a, b, 4ull * w * h));
    }
    puts("bleed: ok");
    return 0;
}
#endif
#endif
