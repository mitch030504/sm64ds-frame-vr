/* port/wasm/host_frame/vr.c -- the game's 3D picture: port_host.h's gpu_* and vr_* imports.
 *
 * Without a headset the module gets the picture back and shows it as ever. With one it hands over each picture of a
 * level twice: flat, in case something wants the pixels after all, and as the eyes need it (vr_scene). The latter waits
 * in one of a few slots until gpu_present or gpu_show says that it is on, and stays there for as long as the headset
 * shows it. The 2D that belongs to it, the overlay, goes to the headset as a panel of its own (xr_overlay). */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gx_vk.h"
#include "host.h"
#include "moves.h"
#include "testaid.h"
#include "vr.h"
#include "vr_view.h"
#include "xr.h"

typedef struct w2c_port P;
typedef struct { uint32_t fb; int32_t stride, w, h, dst[4], fade, white; } Card;                             /* PortGpuCard */
typedef struct { uint32_t fb; int32_t stride, w, h, fade, white, slot; } Compose;                            /* PortGpuCompose */
typedef struct { int32_t slot, w, h, dst[4]; } Show;                                                         /* PortGpuShow */
typedef struct {                                                                                             /* PortGpuSettle */
    uint32_t fb, cover;
    int32_t stride, w, h, rect[4];
    uint32_t outside;
    int32_t fade, white;
    uint32_t mask;
    int32_t mask_stride, shown3d, clear_opaque;
} Settle;
_Static_assert(sizeof(VrScene) == 17 * 4 && sizeof(Card) == 40 && sizeof(Compose) == 28 && sizeof(Show) == 28 && sizeof(Settle) == 64, "update from port_host.h");

static int g_state;                /* 0 not tried, 1 ready, -1 no */
static GxScene *g_flat;

/* A slot is free when nobody holds it and the chip is done with it. */
typedef struct { GxScene *s; VrPicture p; int holds; uint64_t last; } Slot;
static Slot g_slot[16];
static int g_new = -1, g_held[3] = {-1, -1, -1}, g_shown = -1;      /* the holders: just made, gpu_compose's targets, on */
/* The game hands a tick's pictures over all at once; they go up in this order, one at every refresh. A tick has four at 120 Hz. */
enum { ROW = 5 };
static int g_row[ROW] = {-1, -1, -1, -1, -1}, g_nrow;               /* g_lock */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;          /* holds, last, g_shown, g_done, g_flat_since */
static uint64_t g_done, g_flat_since;
static int g_kept_w, g_kept_h;
static float g_head[3];            /* g_lock */
VrWish vr_wish = {VR_RIDE, 0, 0, 100};
static float g_feet[3]; static int g_mario;
int vr_first(void) { return vr_wish.view == VR_MARIO; }
void vr_mario(const float feet[3]) { memcpy(g_feet, feet, sizeof g_feet); g_mario = 1; }
static struct { unsigned ticks, between, flat, settled, lost; } g_n;

static void hold(int *who, int i)                                   /* g_lock held */
{
    if (i >= 0) ++g_slot[i].holds;
    if (*who >= 0) --g_slot[*who].holds;
    *who = i;
}

/* SM64_HOST_VR=1, a test aid: a run without a headset makes the pictures for one, and SM64_HOST_SHOTS saves both eyes.
   2: the game draws for a headset but shows its flat picture, which must be that of a run without any of it. */
static int pretend(void)
{
    static int is = -1;
    if (is < 0) { const char *e = getenv("SM64_HOST_VR"); is = e && !xr_on() ? atoi(e) : 0; }
    return is;
}

u32 w2c_port_gpu_ready(P *p)
{
    (void)p;
    const char *e = getenv("SM64_HOST_GPU");     /* 0: the game draws its 3D itself, the reference */
    if (!g_state) {
        g_state = !(e && *e == '0') && (xr_start() || gx_vk_open(NULL)) ? 1 : -1;
        if (g_state > 0) g_flat = gx_scene_new();
    }
    return g_state > 0;
}

u32 w2c_port_vr_on(P *p) { return w2c_port_gpu_ready(p) && (xr_on() || pretend()); }
u32 w2c_port_gpu_card_ok(P *p) { return w2c_port_vr_on(p) && pretend() != 2; }

u32 w2c_port_gpu_draw(P *p, u32 at)
{
    (void)p;
    if (g_state <= 0 || !gx_scene_load(g_flat, at, 0)) return 0;
    g_kept_w = (int)ld32(at + 20);
    g_kept_h = (int)ld32(at + 24);
    return 1;
}

void w2c_port_gpu_read(P *p, u32 fb, u32 cover)
{
    (void)p;
    int w, h;
    const uint32_t *px = gx_scene_flat(g_flat, &w, &h);
    const u32 stride = (u32)gx_scene_stride(g_flat);
    for (int y = 0; y < h; ++y, px += w)
        for (int x = 0; x < w; ++x) {
            const u32 i = (u32)y * stride + (u32)x;
            if (px[x] >> 24) st32(fb + 4 * i, px[x] | 0xFF000000u);
            st8(cover + i, px[x] >> 24 != 0);
        }
}

/* The highest ground under the head that is not above the game camera, which the game itself keeps over the ground. Is there none at all, then the head may
   be in a hill beside the camera: the lowest ground over it. */
static float ground(u32 frame, const VrScene *v)
{
    float r[3][3], head[3], eye[3], best = -1e6f, over = 1e6f, h;
    if (v->kind != VR_PLAY) return best;
    pthread_mutex_lock(&g_lock);
    memcpy(head, g_head, sizeof head);
    pthread_mutex_unlock(&g_lock);
    vr_level(v->view, r);
    for (int k = 0; k < 3; ++k) eye[k] = VR_UNITS * (r[0][k] * head[0] + r[2][k] * head[2]);   /* at the camera's height */
    float t[3][3];
    for (uint32_t i = 0; gx_frame_solid(frame, &i, t);)
        if (!vr_floor(t, r[1], eye, &h)) continue;
        else if (h > 0.2f * VR_UNITS) over = fminf(over, h);
        else best = fmaxf(best, h);
    return vr_ground(best, over, 3 * VR_UNITS) / VR_UNITS;
}
void vr_head(const float at[3])
{
    pthread_mutex_lock(&g_lock);
    memcpy(g_head, at, sizeof g_head);
    pthread_mutex_unlock(&g_lock);
}

void vr_none(void) { pthread_mutex_lock(&g_lock); hold(&g_new, -1); pthread_mutex_unlock(&g_lock); }

u32 w2c_port_vr_scene(P *p, u32 frame, u32 at)
{
    VrScene v;
    if (!w2c_port_vr_on(p) || !mem_ok(at, sizeof v)) return 0;
    memcpy(&v, mem_at(at, sizeof v), sizeof v);
    int i = -1;
    pthread_mutex_lock(&g_lock);
    hold(&g_new, -1);
    for (int k = 0; k < (int)(sizeof g_slot / sizeof *g_slot); ++k) if (!g_slot[k].holds && g_slot[k].last <= g_done) i = k;
    if (i >= 0) hold(&g_new, i); else ++g_n.lost;
    pthread_mutex_unlock(&g_lock);
    if (i < 0) return 0;
    Slot *s = &g_slot[i];
    if (!s->s) s->s = gx_scene_new();
    if (!gx_scene_load(s->s, frame, 1)) return 0;
    s->p = (VrPicture){.scene = s->s, .kind = v.kind, .proj = {v.proj[0], v.proj[1]}, .dark = (float)v.wipe / 4096.0f, .ground = ground(frame, &v)};
    memcpy(s->p.view, v.view, sizeof v.view);
    memcpy(s->p.feet, g_feet, sizeof g_feet);
    s->p.mario = g_mario;
    g_mario = 0;
    if (v.between) ++g_n.between; else ++g_n.ticks;
    return 1;
}

static uint32_t *g_test_over;
/* The 2D of a tick's picture, and of one between two ticks if it has one of its own. It goes to the headset when its picture is put up. */
typedef struct {
    uint32_t *px;
    const uint32_t *row[4096];           /* its rows, NULL: nothing there; what doesn't move between ticks are the tick's own (base: its id) */
    int have, w, h, fade, left, y0, y1;  /* y0 to y1: where something moves or the program writes itself */
    unsigned id, base;
} Over;
static Over g_over[2], *g_goes[3];       /* g_goes: with gpu_compose's targets */
static unsigned g_overs;
static uint32_t faded(uint32_t c, int fade, int white)
{
    uint32_t out = 0xFF000000u;
    for (int k = 0; k < 24; k += 8) {
        const int v = (int)(c >> k & 255);
        out |= (uint32_t)(white ? v + ((255 - v) * fade >> 12) : v - (v * fade >> 12)) << k;
    }
    return out;
}

static struct { u32 at; int stride, code; } g_mask;     /* code: the bit that says that the 3D is dimmed there */
void w2c_port_vr_mask(P *p, u32 at, u32 stride, u32 shown3d, u32 clear_opaque)
{
    (void)p;
    g_mask.at = at;
    g_mask.stride = (int)stride;
    g_mask.code = shown3d || clear_opaque ? 1 : 2;
}

/* What the program writes itself, laid over the 2D's pixels (colours multiplied by alpha): 0 the names of other players, under the 2D; 1 chat and
   such, over it. Pixels are 0xAARRGGBB, colours not multiplied; alpha 0 with a number: what is under it, shifted down that far. */
static struct { u32 at; int stride, rect[4]; } g_text[2];
void w2c_port_vr_text(P *p, u32 which, u32 at, u32 stride, const int32_t rect[4])
{
    (void)p;
    if (which > 1) return;
    g_text[which].at = at;
    g_text[which].stride = (int)stride;
    memcpy(g_text[which].rect, rect, sizeof g_text[which].rect);
}

static uint32_t text_over(uint32_t t, uint32_t under)
{
    const uint32_t a = t >> 24, left = 255 - a, n = t & 31;
    if (!t) return under;
    if (!a) return (255 - ((255 - (under >> 24)) >> n)) << 24 | (under >> 16 & 255) >> n << 16 | (under >> 8 & 255) >> n << 8 | (under & 255) >> n;
    uint32_t out = 0;
    for (int k = 0; k < 24; k += 8) out |= ((t >> k & 255) * a + (under >> k & 255) * left) / 255 << k;
    return out | (a + (under >> 24) * left / 255) << 24;
}

static void text(int which, uint32_t *px, int w, int h)
{
    const int *r = g_text[which].rect, x1 = r[2] < w ? r[2] : w, y1 = r[3] < h ? r[3] : h;
    if (!g_text[which].at || r[0] < 0 || r[1] < 0 || r[0] >= x1 || r[1] >= y1 || !mem_ok(g_text[which].at, 4ull * (u32)g_text[which].stride * (u32)y1)) return;
    const uint32_t *from = (const uint32_t *)(const void *)mem_at(g_text[which].at, 4);
    for (int y = r[1]; y < y1; ++y)
        for (int x = r[0]; x < x1; ++x) {
            const uint32_t t = from[y * g_text[which].stride + x], u = px[y * w + x];
            if (t) px[y * w + x] = which || !(u >> 24) ? text_over(t, u) : u;
        }
}

static void text_rows(int which, int h, int *y0, int *y1)
{
    const int *r = g_text[which].rect, a = r[1] > 0 ? r[1] : 0, b = r[3] < h ? r[3] : h;
    if (!g_text[which].at || a >= b) return;
    if (a < *y0) *y0 = a;
    if (b > *y1) *y1 = b;
}

/* the first rows of the last two ticks, for a meter that comes back over the edge (moves.h) */
static const uint32_t *before(const uint32_t *from, int stride, int w, int h, int between)
{
    static struct { uint32_t *px; int have, w, h; uint64_t t; } top[2];
    static int now;
    const int n = h / 8;
    if (!between) {
        now ^= 1;
        if (top[now].have < w * n) { free(top[now].px); top[now].px = malloc(4 * (size_t)w * (size_t)n); top[now].have = top[now].px ? w * n : 0; }
        if (!top[now].px) return NULL;
        for (int y = 0; y < n; ++y) memcpy(top[now].px + y * w, from + y * stride, 4 * (size_t)w);
        top[now].w = w; top[now].h = h; top[now].t = host_clock_ns(0);
    }
    return top[!now].px && top[!now].w == w && top[!now].h == h && host_clock_ns(0) - top[!now].t < 150000000ull ? top[!now].px : NULL;
}

/* The 2D of a picture, into o. Colours are multiplied by their alpha. o->left is what is left of the fade for the 3D: all of it, or
   nothing if the mask keeps it to a part of the picture. 0: not possible. */
static int over(Over *o, u32 fb, int stride, int w, int h, int fade, int white, int between)
{
    if (w <= 0 || h <= 0 || stride < w || w > 4096 || h > 4096 || !mem_ok(fb, 4ull * (u32)stride * (u32)h)) return 0;
    if (g_mask.at && (g_mask.stride < w || !mem_ok(g_mask.at, (uint64_t)(u32)g_mask.stride * (u32)h))) return 0;
    if (o->have < w * h) { free(o->px); o->px = malloc(4u * (size_t)w * (size_t)h); o->have = w * h; }
    uint32_t *px = o->px;
    if (!px) host_fatal("out of memory");
    const uint32_t *from = (const uint32_t *)(const void *)mem_at(fb, 4), *top = before(from, stride, w, h, between);
    const uint8_t *mask = g_mask.at && fade ? mem_at(g_mask.at, 1) : NULL;
    int mstride = g_mask.stride, m0 = h, m1 = 0;            /* m0 to m1: the rows that are in `moved` */
    static uint32_t *moved;                                 /* the pixels, and the mask after them */
    if (moves_any(&vr_moves, between, fade)) {
        static int room;
        if (room < w * h) { free(moved); moved = malloc(5u * (size_t)w * (size_t)h); room = w * h; }
        if (!moved) host_fatal("out of memory");
        uint8_t *m = (uint8_t *)(moved + w * h);
        if (mask) m0 = 0, m1 = h;
        else moves_rows(&vr_moves, between, fade, h, &m0, &m1);
        for (int y = m0; y < m1; ++y) {
            memcpy(moved + y * w, from + y * stride, 4u * (size_t)w);
            if (mask) memcpy(m + y * w, mask + y * mstride, (size_t)w);
        }
        moves_do(&vr_moves, between, fade, moved, mask ? m : NULL, w, h, top);
        if (mask) { mask = m; mstride = w; }
    }
    int part = 0;
    if (mask) {                    /* over all of the picture it is a fade like any other */
        for (int y = 0; y < h; y += 8) for (int x = 0; x < w; x += 8) part += !(mask[y * mstride + x] & g_mask.code);
        part = part * 64 > w * h / 50;
    }
    const uint32_t a = (uint32_t)(fade * 255 >> 12), dim = a << 24 | (white ? a * 0x010101u : 0);
    int y0 = m0, y1 = m1;
    text_rows(0, h, &y0, &y1);
    text_rows(1, h, &y0, &y1);
    const Over *t = &g_over[0];
    o->y0 = y0; o->y1 = y1;
    o->base = 0;
    if (between && !fade && t->id && t->fade == white << 16 && t->w == w && t->h == h) {      /* the rest is as it was at the tick */
        y0 = t->y0 < y0 ? t->y0 : y0; y1 = t->y1 > y1 ? t->y1 : y1;
        memcpy(o->row, t->row, sizeof *t->row * (size_t)h);
        o->base = t->id;
    } else y0 = 0, y1 = h;
    for (int y = y0; y < y1; ++y) {
        const uint8_t *m = mask ? mask + y * mstride : NULL;
        const uint32_t *f = y >= m0 && y < m1 ? moved + y * w : from + y * stride;
        uint32_t *to = px + y * w, any = 0;
        if (!fade) for (int x = 0; x < w; ++x) any |= to[x] = f[x] >> 24 == 0xFF ? f[x] : 0;
        else for (int x = 0; x < w; ++x) any |= to[x] = f[x] >> 24 == 0xFF ? !m || m[x] & 4 ? faded(f[x], fade, white) : f[x] : part && m[x] & g_mask.code ? dim : 0;
        o->row[y] = any || (y >= o->y0 && y < o->y1) ? to : NULL;
    }
    text(0, px, w, h);
    text(1, px, w, h);
    o->w = w; o->h = h;
    o->fade = fade | white << 16;
    o->left = part ? 0 : fade;
    o->id = ++g_overs;
    return 1;
}

int vr_eyes(float clip[GX_CLIP], VrRig *rig, const VrPicture *p, float rush, uint32_t w, uint32_t h)
{
    static float shown;
    static int on;
    const int mario = p->kind == VR_PLAY && p->mario, table = mario && vr_wish.view == VR_TABLE;
    const float is = vr_heading(p->view);
    shown = on && mario ? vr_snap(shown, is, vr_wish.turn) : is;
    on = mario;
    vr_rig(rig, p->view, mario ? p->feet : NULL, shown, &vr_wish);
    const float more[8] = {table ? 0 : rush * (float)vr_wish.edges / 2, 2 / (float)w, 2 / (float)h, 0, p->feet[0], p->feet[1], p->feet[2], table ? VR_DISC * rig->k * VR_UNITS : 0};
    memcpy(clip + 36, more, sizeof more);
    return table;
}

static int clamp_fade(int f) { return f < 0 ? 0 : f > 4096 ? 4096 : f; }

/* two eyes 63 mm apart that see 100 degrees */
static void test_clip(float clip[GX_CLIP], const VrPicture *v, const float h[5], uint32_t n)
{
    VrRig rig;
    static int set;
    const char *s = getenv("SM64_HOST_VR_WISH"), *r = getenv("SM64_HOST_VR_RUSH");       /* view,turn,edges,size */
    if (!set++ && s) sscanf(s, "%d,%d,%d,%d", &vr_wish.view, &vr_wish.turn, &vr_wish.edges, &vr_wish.size);
    vr_eyes(clip, &rig, v, r ? (float)atof(r) : 0, n, n);
    const float a = h[0] / 114.59156f, b = h[1] / 114.59156f, wide = tanf(0.8727f);
    for (int i = 0; i < 2; ++i) {
        const float ipd = i ? 0.0315f : -0.0315f;
        VrEye e = {{cosf(a) * sinf(b), sinf(a) * cosf(b), -sinf(a) * sinf(b), cosf(a) * cosf(b)},
                   {h[2] + ipd * cosf(2 * a), h[3], h[4] - ipd * sinf(2 * a)}, -wide, wide, wide, -wide};
        if (v->kind == VR_CUTSCENE) vr_screen_clip(clip + 16 * i, v->proj, i ? 1 : -1, 0.063f, 3.6f, VR_SCREEN);
        else { vr_rig_eye(&e, &rig); vr_eye_clip(clip + 16 * i, v->view, &e, VR_UNITS); }
    }
    vr_fade(clip + 32, v->fade, v->white, v->dark);
}

/* both eyes and the 2D over them, as a picture for SM64_HOST_SHOTS; SM64_HOST_VR_HEAD="yaw,pitch,x,y,z": degrees, metres */
static uint32_t test_shot(const VrPicture *v)
{
    enum { N = 768 };
    static uint32_t out[N * N * 2];
    if (!aid_wants()) return aid_present(NULL, 2 * N, N, 0);
    float h[5] = {0}, clip[GX_CLIP];
    const char *e = getenv("SM64_HOST_VR_HEAD");
    if (e) sscanf(e, "%f,%f,%f,%f,%f", &h[0], &h[1], &h[2], &h[3], &h[4]);
    test_clip(clip, v, h, N);
    const uint32_t *px = gx_scene_eyes(v->scene, N, N, clip);
    for (int y = 0; y < N; ++y)
        for (int x = 0; x < 2 * N; ++x) {
            uint32_t c = px[(x / N * N + y) * N + x % N];
            const int ox = (x % N - N / 6) * g_kept_w / (N * 2 / 3), oy = (y - N / 4) * g_kept_h / (N / 2);
            if (g_test_over && x % N >= N / 6 && ox < g_kept_w && y >= N / 4 && oy < g_kept_h) {
                const uint32_t o = g_test_over[oy * g_kept_w + ox], left = 255 - (o >> 24);
                c = o + (((c & 0xFF00FF) * left >> 8 & 0xFF00FF) | ((c >> 8 & 0xFF) * left & 0xFF00));
            }
            out[y * 2 * N + x] = c;
        }
    return aid_present(out, 2 * N, N, 8 * N);
}

static void row_next(void)                                          /* g_lock held: the first of the row goes up */
{
    hold(&g_shown, g_row[0]);
    for (int k = 1; k < g_nrow; ++k) hold(&g_row[k - 1], g_row[k]);
    hold(&g_row[--g_nrow], -1);
}
int vr_waiting(void)
{
    pthread_mutex_lock(&g_lock);
    const int n = g_nrow;
    pthread_mutex_unlock(&g_lock);
    return n;
}

static u32 show(int i, const Over *o, const int32_t dst[4])
{
    if (i < 0) return (u32)-1;
    static unsigned serial, sent;
    if (o->base && o->base != g_over[0].id) ;         /* its tick is gone */
    else if (!xr_on()) {
        static int have;
        if (have < o->w * o->h) { free(g_test_over); g_test_over = malloc(4u * (size_t)o->w * (size_t)o->h); have = o->w * o->h; }
        for (int y = 0; g_test_over && y < o->h; ++y) {
            if (o->row[y]) memcpy(g_test_over + y * o->w, o->row[y], 4u * (size_t)o->w);
            else memset(g_test_over + y * o->w, 0, 4u * (size_t)o->w);
        }
    } else if (o->id != sent && xr_overlay(o->row, o->w, o->h, serial + 1)) sent = o->id;
    const uint64_t t0 = host_clock_ns(0);
    pthread_mutex_lock(&g_lock);
    while (xr_on() && g_nrow == ROW && host_clock_ns(0) - t0 < 50000000ull) {      /* full: until the next refresh takes one */
        pthread_mutex_unlock(&g_lock);
        host_sleep_ns(300000);
        pthread_mutex_lock(&g_lock);
    }
    const u32 waited = (u32)((host_clock_ns(0) - t0) / 1000);
    if (g_nrow == ROW) row_next();                                  /* nobody takes any now */
    hold(&g_row[g_nrow++], i);
    if (!xr_on()) row_next();
    g_slot[i].p.serial = ++serial;
    g_flat_since = 0;
    pthread_mutex_unlock(&g_lock);
    if (!xr_on()) return test_shot(&g_slot[i].p) + host_presented();
    xr_overlay_at(dst);
    return waited + aid_present(NULL, g_kept_w, g_kept_h, 0) + host_presented();
}

u32 w2c_port_gpu_present(P *p, u32 at)
{
    (void)p;
    Card c;
    if (!mem_ok(at, sizeof c) || g_new < 0 || !g_slot[g_new].p.scene) return (u32)-1;
    memcpy(&c, mem_at(at, sizeof c), sizeof c);
    c.fade = clamp_fade(c.fade);
    if (!over(&g_over[0], c.fb, c.stride, c.w, c.h, c.fade, c.white != 0, 0)) return (u32)-1;
    g_slot[g_new].p.fade = (float)g_over[0].left / 4096.0f;
    g_slot[g_new].p.white = c.white != 0;
    return show(g_new, &g_over[0], c.dst);
}

u32 w2c_port_gpu_compose(P *p, u32 at)
{
    (void)p;
    Compose c;
    if (!mem_ok(at, sizeof c) || g_new < 0 || !g_slot[g_new].p.scene) return 0;
    memcpy(&c, mem_at(at, sizeof c), sizeof c);
    if (c.slot < 1 || c.slot > 2) return 0;
    c.fade = clamp_fade(c.fade);
    const int white = c.white != 0, between = c.slot == 2;
    static int slid;                             /* the tick's own has pieces on their way, which are elsewhere between */
    if (!between) slid = vr_moves.slide;
    Over *o = &g_over[between];
    if (!between || slid || moves_any(&vr_moves, 1, c.fade) || g_over[0].fade != (c.fade | white << 16)) { if (!over(o, c.fb, c.stride, c.w, c.h, c.fade, white, between)) return 0; }
    else o = &g_over[0];
    g_goes[c.slot] = o;
    g_slot[g_new].p.fade = (float)o->left / 4096.0f;
    g_slot[g_new].p.white = white;
    pthread_mutex_lock(&g_lock);
    hold(&g_held[c.slot], g_new);
    pthread_mutex_unlock(&g_lock);
    return 1;
}

u32 w2c_port_gpu_show(P *p, u32 at)
{
    (void)p;
    Show s;
    if (!mem_ok(at, sizeof s)) return (u32)-1;
    memcpy(&s, mem_at(at, sizeof s), sizeof s);
    return (s.slot == 1 || s.slot == 2) && g_goes[s.slot] ? show(g_held[s.slot], g_goes[s.slot], s.dst) : (u32)-1;
}

/* The kept picture as an ordinary one: hal/gpu_raster.cpp, cp_combine, the brightness mask's take, cp_fade. */
u32 w2c_port_gpu_settle(P *p, u32 at)
{
    (void)p;
    Settle s;
    int w, h;
    if (g_state <= 0 || !mem_ok(at, sizeof s)) return 0;
    memcpy(&s, mem_at(at, sizeof s), sizeof s);
    if (s.w != g_kept_w || s.h != g_kept_h || s.stride < s.w || !mem_ok(s.fb, 4ull * (u32)s.stride * (u32)s.h) ||
        (s.cover && !mem_ok(s.cover, (uint64_t)s.stride * (u32)s.h)) || (s.mask && !mem_ok(s.mask, (uint64_t)(u32)s.mask_stride * (u32)s.h))) return 0;
    const uint32_t *px = gx_scene_flat(g_flat, &w, &h);
    const uint32_t clear = 0xFF000000u | gx_scene_clear(g_flat);
    const int fade = clamp_fade(s.fade);
    ++g_n.settled;
    for (int y = 0; y < h; ++y, px += w) {
        uint32_t *d = (uint32_t *)(void *)mem_at(s.fb + 4 * (u32)(y * s.stride), 4);
        for (int x = 0; x < w; ++x) {
            const int cov = px[x] >> 24 != 0, in = x >= s.rect[0] && x < s.rect[0] + s.rect[2] && y >= s.rect[1] && y < s.rect[1] + s.rect[3];
            const uint32_t o = d[x], mode = o >> 24;
            uint32_t c = mode == 0xFF || (mode == 0xFE && !cov) ? o : cov ? px[x] : in ? clear : s.outside;
            int take = 1;
            if (s.mask) {
                const int code = ld8(s.mask + (u32)(y * s.mask_stride + x)), three = code & (s.clear_opaque || (s.shown3d && cov) ? 1 : 2);
                take = mode == 0xFF || (mode == 0xFE && !cov) ? code >> 2 & 1 : three != 0;
            }
            d[x] = fade && take ? faded(c, fade, s.white) : c | 0xFF000000u;
            if (s.cover) st8(s.cover + (u32)(y * s.stride + x), (uint8_t)cov);
        }
    }
    return 1;
}

/* ------------------------------------------------------------------ for the headset's thread */
void vr_take(VrPicture *out, uint64_t frame, uint64_t done, int unseen)
{
    pthread_mutex_lock(&g_lock);
    g_done = done;
    /* a level's picture now and then comes flat, one tick long: only a row of them is another screen */
    if (g_flat_since && host_clock_ns(0) - g_flat_since > 150000000ull) { while (g_nrow) row_next(); hold(&g_shown, -1); }
    else if (g_nrow && (!unseen || g_nrow == ROW)) row_next();       /* all is black: a full row first, a level's first ticks take longer */
    if (g_shown < 0) memset(out, 0, sizeof *out);
    else {
        g_slot[g_shown].last = frame;
        *out = g_slot[g_shown].p;
    }
    pthread_mutex_unlock(&g_lock);
}

void vr_flat(void)
{
    pthread_mutex_lock(&g_lock);
    if (!g_flat_since) g_flat_since = host_clock_ns(0);
    ++g_n.flat;
    pthread_mutex_unlock(&g_lock);
}

void vr_report(void)
{
    host_log("[vr] pictures: %u of ticks, %u between, %u flat, %u settled, %u without a slot\n", g_n.ticks, g_n.between, g_n.flat, g_n.settled, g_n.lost);
    memset(&g_n, 0, sizeof g_n);
}
