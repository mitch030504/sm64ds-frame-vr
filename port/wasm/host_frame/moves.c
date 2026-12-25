/* port/wasm/host_frame/moves.c -- see moves.h. Test: cc -DTEST moves.c -o /var/tmp/moves && /var/tmp/moves */
#include <stdlib.h>
#include <string.h>
#include "moves.h"

Moves vr_moves;

static int low(int a, int b) { return a < b ? a : b; }
static int high(int a, int b) { return a > b ? a : b; }
static int glides(const Moves *m, int fade) { return m->glide > 0 && !fade && !m->cut; }
static int cuts(const Moves *m, int fade) { return m->cut && !(m->closing && !fade); }

int moves_any(const Moves *m, int between, int fade)
{
    return m->slide > 0 || (between && (glides(m, fade) || m->scroll || m->patch || cuts(m, fade)));
}

static void rows(int a, int b, int h, int *y0, int *y1)
{
    a = high(a, 0); b = low(b, h);
    if (a < b) { *y0 = low(*y0, a); *y1 = high(*y1, b); }
}
void moves_rows(const Moves *m, int between, int fade, int h, int *y0, int *y1)
{
    for (int i = 0; between && glides(m, fade) && i < m->glide; ++i) {
        const int dy = m->by[i][1];
        rows(m->zone[i][1], m->zone[i][3], h, y0, y1);
        rows(m->rect[i][1], m->rect[i][3], h, y0, y1);
        rows(m->rect[i][1] + dy, m->rect[i][3] + dy, h, y0, y1);
        if (m->band[i] > 0) rows(0, dy, h, y0, y1);
    }
    if (between && m->scroll > 0 && !m->cut) rows(m->lines[1], m->lines[3], h, y0, y1);
    if (between && m->patch) rows(m->piece[1], m->piece[3], h, y0, y1);
    for (int i = 0; i < m->slide; ++i) {
        rows(m->hud[i][1], m->hud[i][3], h, y0, y1);
        rows(m->hud[i][1] + m->to[i][1], m->hud[i][3] + m->to[i][1], h, y0, y1);
    }
    if (between && cuts(m, fade)) rows(m->outer[1], m->outer[3], h, y0, y1);
}

/* r of `from` into px, dx and dy further, as far as both places are in the picture; from NULL: empties r itself */
static void piece(uint32_t *px, const uint32_t *from, int w, int h, const int r[4], int dx, int dy)
{
    const int x1 = high(r[0], high(0, -dx)), y1 = high(r[1], high(0, -dy)), x2 = low(r[2], low(w, w - dx)), y2 = low(r[3], low(h, h - dy));
    for (int y = y1; y < y2 && x1 < x2; ++y) {
        uint32_t *to = px + (y + dy) * w + x1 + dx;
        if (from) memcpy(to, from + y * w + x1, 4 * (size_t)(x2 - x1));
        else memset(to, 0, 4 * (size_t)(x2 - x1));
    }
}

void moves_do(const Moves *m, int between, int fade, uint32_t *px, uint8_t *mask, int w, int h, const uint32_t *before)
{
    static uint32_t *was;
    static int have;
    if (w < 1 || h < 1) return;
    if (have < w * h) { free(was); was = malloc(4 * (size_t)w * (size_t)h); have = was ? w * h : 0; }
    if (!was) return;                                        /* the tick's own place then */
    int y0 = h, y1 = 0;
    moves_rows(m, between, fade, h, &y0, &y1);
    if (y0 >= y1) return;
    const size_t skip = (size_t)y0 * (size_t)w, size = 4 * (size_t)w * (size_t)(y1 - y0);
    memcpy(was + skip, px + skip, size);
    if (between && glides(m, fade)) {
        int go[3];
        for (int i = 0; i < m->glide; ++i) go[i] = m->band[i] <= 0 || (before && m->band[i] <= h / 8 && m->band[i] >= m->by[i][1]);
        for (int i = 0; i < m->glide; ++i) if (go[i]) piece(px, NULL, w, h, m->zone[i], 0, 0);
        for (int i = 0; i < m->glide; ++i) if (go[i]) piece(px, was, w, h, m->rect[i], m->by[i][0], m->by[i][1]);
        for (int i = 0; i < m->glide; ++i) {                 /* what comes back over the edge is not in this tick, but was in the one before */
            const int dy = m->by[i][1], st = m->band[i], x1 = high(0, m->rect[i][0] + m->by[i][0]), x2 = low(w, m->rect[i][2] + m->by[i][0]);
            if (go[i] && st > 0 && dy > 0 && x1 < x2) for (int y = 0; y < dy; ++y) memcpy(px + y * w + x1, before + (st - dy + y) * w + x1, 4 * (size_t)(x2 - x1));
        }
    }
    if (between && m->scroll > 0 && !m->cut) {
        const int x1 = high(0, m->lines[0]), y1 = high(0, m->lines[1]), x2 = low(w, m->lines[2]), y2 = low(h, m->lines[3]), d = low(m->scroll, y2 - y1);
        for (int y = y2 - 1; y >= y1 && x1 < x2; --y) {
            uint32_t *to = px + y * w + x1;
            if (y - d < y1) { memset(to, 0, 4 * (size_t)(x2 - x1)); continue; }
            memcpy(to, was + (y - d) * w + x1, 4 * (size_t)(x2 - x1));
            if (mask) memcpy(mask + y * w + x1, mask + (y - d) * w + x1, (size_t)(x2 - x1));
        }
    }
    if (between && m->patch) {
        const int *r = m->piece;
        for (int y = high(0, r[1]); y < low(h, r[3]); ++y)
            for (int x = high(0, r[0]); x < low(w, r[2]); ++x) px[y * w + x] = m->px[(y - r[1]) * (r[2] - r[0]) + x - r[0]];
    }
    if (m->slide > 0) {
        memcpy(was + skip, px + skip, size);
        for (int i = 0; i < m->slide; ++i) piece(px, NULL, w, h, m->hud[i], 0, 0);
        for (int i = 0; i < m->slide; ++i) piece(px, was, w, h, m->hud[i], m->to[i][0], m->to[i][1]);
    }
    if (between && cuts(m, fade)) {
        const int *o = m->outer, *n = m->inner;
        for (int y = high(0, o[1]); y < low(h, o[3]); ++y)
            for (int x = high(0, o[0]); x < low(w, o[2]); ++x) {
                if (y >= n[1] && y < n[3] && x >= n[0] && x < n[2]) { x = n[2] - 1; continue; }
                px[y * w + x] = 0;
                if (mask) mask[y * w + x] = m->closing ? 0xFF : 0;      /* closing: its dark pane without text; opening: the level as it is */
            }
    }
}

#ifdef TEST
#include <assert.h>
#include <stdio.h>
enum { W = 16, H = 16 };
static uint32_t px[W * H], before[W * H / 8];
static uint8_t mask[W * H];
static void fresh(void) { for (int i = 0; i < W * H; ++i) { px[i] = 1000u + (uint32_t)i; mask[i] = 1; } for (int i = 0; i < W * H / 8; ++i) before[i] = 5000u + (uint32_t)i; }
#define AT(x, y) px[(y) * W + (x)]
static void outside(const Moves *m, int between, int fade)        /* nothing changed there; px was fresh() */
{
    int y0 = H, y1 = 0;
    moves_rows(m, between, fade, H, &y0, &y1);
    for (int i = 0; i < W * H; ++i) assert((i / W >= y0 && i / W < y1) || px[i] == 1000u + (uint32_t)i);
}
int main(void)
{
    Moves m = {0};
    assert(!moves_any(&m, 1, 0));
    m = (Moves){.slide = 2, .hud = {{0, 0, 4, 2}, {12, 0, 16, 2}}, .to = {{-3, 0}, {9, 0}}};      /* off to the left; off the screen altogether */
    assert(moves_any(&m, 0, 9));
    fresh(); moves_do(&m, 0, 0, px, NULL, W, H, NULL); outside(&m, 0, 0);
    assert(AT(0, 0) == 1003 && AT(1, 0) == 0 && AT(3, 1) == 0 && AT(4, 0) == 1004 && AT(12, 0) == 0 && AT(15, 1) == 0 && AT(0, 2) == 1032);
    m = (Moves){.glide = 1, .rect = {{4, 4, 8, 6}}, .zone = {{2, 4, 8, 6}}, .by = {{-2, 0}}};
    assert(moves_any(&m, 1, 0) && !moves_any(&m, 1, 5) && !moves_any(&m, 0, 0));
    fresh(); moves_do(&m, 1, 0, px, NULL, W, H, NULL); outside(&m, 1, 0);
    assert(AT(2, 4) == 1068 && AT(5, 4) == 1071 && AT(6, 4) == 0 && AT(8, 4) == 1072 && AT(1, 4) == 1065);
    m = (Moves){.glide = 1, .rect = {{4, 0, 8, 6}}, .zone = {{4, 0, 8, 7}}, .by = {{0, 1}}, .band = {2}};  /* a meter half gone over the edge */
    fresh(); moves_do(&m, 1, 0, px, NULL, W, H, NULL); outside(&m, 1, 0);
    assert(AT(4, 0) == 1004);                                                                     /* nothing kept of the tick before: stays */
    moves_do(&m, 1, 0, px, NULL, W, H, before);
    assert(AT(4, 0) == 5020 && AT(4, 1) == 1004 && AT(7, 6) == 1087 && AT(4, 7) == 1116);
    m = (Moves){.scroll = 3, .lines = {2, 2, 6, 10}};
    fresh(); mask[2 * W + 2] = 7; moves_do(&m, 1, 4, px, mask, W, H, NULL); outside(&m, 1, 4);
    assert(AT(2, 2) == 0 && AT(5, 4) == 0 && AT(2, 5) == 1034 && mask[5 * W + 2] == 7 && AT(2, 10) == 1162 && AT(6, 3) == 1054);
    uint32_t p[4] = {1, 2, 3, 4};
    m = (Moves){.patch = 1, .piece = {15, 3, 17, 5}, .px = p};
    fresh(); moves_do(&m, 1, 0, px, NULL, W, H, NULL); outside(&m, 1, 0);
    assert(AT(15, 3) == 1 && AT(15, 4) == 3 && AT(0, 4) == 1064);
    m = (Moves){.cut = 1, .outer = {2, 2, 10, 10}, .inner = {4, 4, 8, 8}, .closing = 1};
    assert(!moves_any(&m, 1, 0) && moves_any(&m, 1, 5));
    fresh(); moves_do(&m, 1, 5, px, mask, W, H, NULL); outside(&m, 1, 5);
    assert(AT(2, 2) == 0 && mask[2 * W + 2] == 0xFF && AT(4, 4) == 1068 && AT(7, 7) == 1119 && AT(8, 7) == 0 && AT(10, 7) == 1122 && mask[4 * W + 4] == 1);
    puts("moves: ok");
    return 0;
}
#endif
