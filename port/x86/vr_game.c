/* port/x86/vr_game.c -- the headset's side of the translated game. Takes the place of the program's Direct3D (hal/gpu_raster.cpp,
   gpu_present.cpp) behind the same functions, and keeps the second list of triangles that port/wasm/host_frame draws each eye from:
   what port/wasm/host/gpu_host.cpp, vr.cpp and PORT_VR in ntr/gx.cpp are to the build from source. Without a headset or a window
   (X86_SIZE) every function here is the program's own. hooks.txt has the names. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "run.h"
#include "hooks.h"
#include "host_x86.h"
#include "moves.h"
#include "xr.h"
#include "vr.h"

#define A(k) L32(c->esp + 4 + 4 * (u32)(k))                 /* a function's arguments, before it is called on */
#define BACKTO(v) do { c->eax = (u32)(v); c->esp += 4; return; } while (0)
/* the program's own, called from here */
static u32 own(Cpu *c, void (*f)(Cpu *), int n, const u32 *a)
{
    const u32 esp = c->esp;
    for (int k = n; k--;) { c->esp -= 4; S32(c->esp, a[k]); }
    c->esp -= 4; S32(c->esp, 0);
    f(c);
    c->esp = esp;
    return c->eax;
}
static int vr(void) { static int on = -1; if (on < 0) on = host_on() && w2c_port_vr_on(NULL); return on; }

/* ---------------------------------------------------------------- the triangles before the near clip */
enum { VERTEX = 56, TRI = 0xCC, LIST = 1 << 16, PLACE = 197 };          /* GxVertex, GxTriangle; vr_place: 0 world, 1 sky, 2 the screen's; + 4: a rounded model's */
enum { KEEP_FRAME = 0, KEEP_SCENE = 256, KEEP_RETIRED = 512 };          /* what is handed to the host stands in g_at */
static u32 g_list[2], g_count[2], g_at; static int g_between;           /* the tick's own, and that of a picture between two ticks */
static int g_kind, g_next, g_screen, g_wipes[2], g_flat;
static i32 g_view[2][12]; static float g_proj[2], g_up[3] = {0, 1, 0}, g_alpha;
#define PROJ(k) LF(AT_gx_state + 4 + 4 * (k))
#define POS(k) LF(AT_gx_state + 0x44 + 4 * (k))

/* OTHER PLAYERS (online). Between two ticks the program moves their triangles on the graphics card itself, past emit_tri_near: here the
   ones of the last two ticks are kept, and the picture between gets them on their way from one to the other. */
enum { LAYER = 0xC5, POLY = 0xC1, GHOSTS = 32 * 900 };                  /* GxTriangle: another player's (gx_set_ghost_layer), its polygon ID */
static struct Ghosts { u8 t[GHOSTS][TRI]; int n, of[64]; } g_ghosts[2]; static int g_new;
static void ghost_keep(u32 t)
{
    struct Ghosts *g = &g_ghosts[g_new];
    if (g->n < GHOSTS) { memcpy(g->t[g->n++], AT(t), TRI); ++g->of[L8(t + POLY) & 63]; }     /* shortcut: a full world of 32 with more than 900 each loses the last ones */
}
static void ghosts_between(float at)
{
    const struct Ghosts *now = &g_ghosts[g_new], *was = &g_ghosts[!g_new];
    int next[64] = {0};
    for (int i = 0; i < now->n && g_count[1] < LIST; ++i) {
        const u32 t = g_list[1] + TRI * g_count[1]++; const int id = now->t[i][POLY] & 63;
        memcpy(AT(t), now->t[i], TRI);
        if (now->of[id] != was->of[id]) continue;                       /* came, left or changed shape: no way from there to here */
        int k = next[id]; while (was->t[k][POLY] != now->t[i][POLY]) ++k;
        next[id] = k + 1;
        for (u32 v = 28; v < 3 * VERTEX; v += VERTEX) {
            float a[3]; memcpy(a, was->t[k] + v, sizeof a);
            const float dx = LF(t + v) - a[0], dy = LF(t + v + 4) - a[1], dz = LF(t + v + 8) - a[2];
            if (dx * dx + dy * dy + dz * dz > 30 * 30) break;           /* somewhere else at once: a warp */
            SF(t + v, a[0] + dx * at); SF(t + v + 4, a[1] + dy * at); SF(t + v + 8, a[2] + dz * at);
        }
    }
}

/* THEIR NAMES. The program writes them on a sheet that lies over its picture; the headset's 2D is a panel that comes along with the head, and there
   they would be over nobody. So each one's piece of the sheet becomes a sign in the world, over its player and as large as on the flat picture. */
enum { NAMES = 32, NAME_ID = 0xF7000000 };                              /* texture ids the program has not got */
static struct Name { u32 px, room, id, hash; int seen, shown, w, h; float dx, dy, kx, ky, at[2][3]; } g_name[NAMES];   /* px: the piece; dx, dy: its corner from the player's place; kx, ky: tangent of a pixel */
static u32 g_name_ids, g_name_old[2 * NAMES]; static int g_name_olds, g_tick_no;

static void name_take(u32 sheet, i32 stride, const i32 b[4])
{
    int best = -1; float far = 1e9f;
    for (int i = 0; i < (int)L32(AT_names) && i < NAMES; ++i) {
        const u32 it = AT_name + 256u * (u32)i; const float d = fabsf(LF(it + 4) - 0.5f * (float)(b[0] + b[2])) + fabsf(LF(it + 8) - (float)b[3]);
        if (d < far) { far = d; best = i; }
    }
    const int w = b[2] - b[0], h = b[3] - b[1];
    if (best < 0 || w < 1 || h < 1 || w > 4096 || h > 4096) return;
    const u32 it = AT_name + 256u * (u32)best, who = L32(it);
    if (who >= NAMES || LF(AT_name_proj) == 0 || LF(AT_name_proj + 20) == 0 || LF(AT_name_wide) == 0 || (i32)L32(AT_name_view + 8) < 1 || (i32)L32(AT_name_view + 12) < 1) return;
    struct Name *n = &g_name[who];
    const u32 need = 4u * (u32)w * (u32)h;
    if (n->room < need) { if (n->px) heap_put(n->px); n->px = heap_get(2 * need); n->room = 2 * need; }
    u32 hash = 2166136261u ^ (u32)w;
    for (int y = 0; y < h; ++y) {
        u32 *from = (u32 *)AT(sheet + 4u * (u32)((b[1] + y) * stride + b[0])), *to = (u32 *)AT(n->px + 4u * (u32)(y * w));
        for (int x = 0; x < w; ++x) {
            const u32 t = from[x];
            to[x] = t && !(t >> 24) ? (255u - (255u >> (t & 31))) << 24 : t;          /* "darker by so much": black that lets the rest through */
            hash = (hash ^ to[x]) * 16777619u;
        }
        memset(from, 0, 4u * (size_t)w);
    }
    if (hash != n->hash || w != n->w || h != n->h) {
        if (n->id && g_name_olds < 2 * NAMES) g_name_old[g_name_olds++] = n->id;
        n->id = NAME_ID + (++g_name_ids & 0xFFFFFF); n->hash = hash; n->w = w; n->h = h;
    }
    n->kx = 2 / ((float)(i32)L32(AT_name_view + 8) * LF(AT_name_proj) * LF(AT_name_wide));
    n->ky = 2 / ((float)(i32)L32(AT_name_view + 12) * LF(AT_name_proj + 20));
    n->dx = (float)b[0] - LF(it + 4); n->dy = (float)b[1] - LF(it + 8);
    n->seen = g_tick_no;
}

/* into the list of the picture that comes; a tick: where the players are now, between: on the way there */
static void names_put(Cpu *c)
{
    if (!g_between) ++g_tick_no;
    for (u32 who = 0; who < NAMES; ++who) {
        struct Name *n = &g_name[who];
        if (!n->id || g_tick_no - n->seen > 2 || g_count[g_between] + 2 > LIST) continue;
        if (!g_between) {
            const u32 body = L32(AT_players + 4 * who), at = g_at + KEEP_SCENE + 128;
            if (!body) continue;
            if (!CALL(c, AT_body_at, who, at)) memcpy(AT(at), AT(body + 0x5C), 12);
            float p[3];
            for (u32 k = 0; k < 3; ++k) p[k] = (float)(((i32)L32(at + 4 * k) + (k == 1 ? 0xC8000 : 0) + 4) >> 3) / 4096.0f;     /* nt_collect: this far over the feet */
            memcpy(n->at[0], n->at[1], sizeof n->at[0]);
            for (int k = 0; k < 3; ++k) n->at[1][k] = ((float)g_view[1][k] * p[0] + (float)g_view[1][3 + k] * p[1] + (float)g_view[1][6 + k] * p[2] + (float)g_view[1][9 + k]) / 4096.0f;
            const float x = n->at[1][0] - n->at[0][0], y = n->at[1][1] - n->at[0][1], z = n->at[1][2] - n->at[0][2];
            if (n->shown != g_tick_no - 1 || x * x + y * y + z * z > 30 * 30) memcpy(n->at[0], n->at[1], sizeof n->at[0]);
            n->shown = g_tick_no;
        } else if (n->shown != g_tick_no) continue;
        float m[3];
        for (int k = 0; k < 3; ++k) m[k] = g_between ? n->at[0][k] + (n->at[1][k] - n->at[0][k]) * g_alpha : n->at[1][k];
        const float *u = g_up, d = -m[2], l = hypotf(u[2], u[0]);
        if (d < 1 || l < 0.1f) continue;                                 /* behind the camera, or looked at from right above */
        const float X[3] = {u[2] / l, 0, -u[0] / l};                     /* level, and across the camera's view */
        const float Y[3] = {u[0], u[1], u[2]};
        for (u32 tri = 0; tri < 2; ++tri) {
            const u32 t = g_list[g_between] + TRI * g_count[g_between]++;
            memset(AT(t), 0, TRI);
            for (u32 k = 0; k < 3; ++k) {
                const int cx = (tri ? 0x6 : 0x2) >> k & 1, cy = (tri ? 0x4 : 0x6) >> k & 1;      /* 0 0, 1 1, 0 1 and 0 0, 1 0, 1 1 */
                const float a = (n->dx + (float)(cx * n->w)) * n->kx * d, b = -(n->dy + (float)(cy * n->h)) * n->ky * d;
                const u32 v = t + k * VERTEX;
                SF(v + 12, d); SF(v + 16, (float)(cx * n->w)); SF(v + 20, (float)(cy * n->h)); S32(v + 24, 0xFFFFFFFF);
                for (u32 i = 0; i < 3; ++i) SF(v + 28 + 4 * i, m[i] + a * X[i] + b * Y[i]);
            }
            S32(t + 168, n->px); S32(t + 172, (u32)n->w); S32(t + 176, (u32)n->h); S8(t + 180, 1); S32(t + 184, n->id);
            S8(t + 188, 3); S8(t + 189, 30); S8(t + 191, 1); S8(t + POLY, 62);
        }
    }
}

/* Which triangles of the tick are the player's own Mario, counted without the other players'; a picture between two ticks has the same ones in the same order. */
static struct { u32 n[2], from, to; int now; } g_mine;

/* like: a triangle put just before that is drawn the same way, or 0 */
static u32 put(Cpu *c, u32 v0, u32 v1, u32 v2, u32 like)
{
    u32 *n = &g_count[g_between];
    if (*n >= LIST) { static int said; if (!said++) fprintf(stderr, "[vr] more than %d triangles: the rest is left out\n", LIST); return 0; }
    const u32 t = g_list[g_between] + TRI * (*n)++;
    memcpy(AT(t), AT(v0), VERTEX); memcpy(AT(t + VERTEX), AT(v1), VERTEX); memcpy(AT(t + 2 * VERTEX), AT(v2), VERTEX);
    static u8 layer;
    if (like) { if (like != t) memcpy(AT(t + 3 * VERTEX), AT(like + 3 * VERTEX), TRI - 3 * VERTEX); S8(t + LAYER, layer); }
    else {
        memset(AT(t + 3 * VERTEX), 0, TRI - 3 * VERTEX);
        const Cpu keep = *c;                                 /* the caller goes on with its registers */
        own(c, ORIG_fill_tri_state, 1, &t);
        c->eax = keep.eax; c->ecx = keep.ecx; c->edx = keep.edx;
        layer = L8(t + LAYER);
    }
    const int persp = PROJ(3) != 0 || PROJ(7) != 0 || PROJ(11) != 0;
    float m[16]; memcpy(m, AT(AT_gx_state + 0x44), sizeof m);
    /* a wipe's sheet stands at (0, 0, -1) of the camera on every tick; the sky's model on the camera's own place */
    const int fixed = !persp || g_screen || (m[12] == 0 && m[13] == 0 && m[14] == -1);
    const int place = fixed ? 2 : fabsf(m[12]) + fabsf(m[13]) + fabsf(m[14]) < 0.25f ? 1 : 0;
    const int other = L8(t + LAYER) && !place && !g_between;
    S8(t + PLACE, (u32)place);
    /* A CARD (ModelComponents::func_02044534, and the particles) stands in the camera's own axes. Beside the picture it would be seen
       from its edge: it is turned about its own middle to face the camera's place. */
    if (!place && m[2] == 0 && m[6] == 0 && m[8] == 0 && m[9] == 0) {
        const float *u = g_up, d = sqrtf(m[12] * m[12] + m[13] * m[13] + m[14] * m[14]);
        const float z[3] = {-m[12] / d, -m[13] / d, -m[14] / d};
        float x[3] = {u[1] * z[2] - u[2] * z[1], u[2] * z[0] - u[0] * z[2], u[0] * z[1] - u[1] * z[0]};
        const float l = sqrtf(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
        if (l > 0.1f) {
            for (int k = 0; k < 3; ++k) x[k] /= l;
            const float y[3] = {z[1] * x[2] - z[2] * x[1], z[2] * x[0] - z[0] * x[2], z[0] * x[1] - z[1] * x[0]};
            for (u32 k = 0; k < 3; ++k) {
                const u32 v = t + k * VERTEX + 28;
                const float p = LF(v) - m[12], q = LF(v + 4) - m[13], r = LF(v + 8) - m[14];
                for (u32 i = 0; i < 3; ++i) SF(v + 4 * i, m[12 + i] + p * x[i] + q * y[i] + r * z[i]);
            }
        }
    }
    if (other) ghost_keep(t);
    else {
        const u32 k = g_mine.n[g_between]++;
        if (g_between ? k >= g_mine.from && k < g_mine.to : g_mine.now) --*n;      /* the next one takes its place */
    }
    if (!fixed) { g_proj[0] = PROJ(0); g_proj[1] = PROJ(5); }
    return t;
}
static int g_rounded;                                        /* its triangles are taken already */
#define ONLY_OURS (g_next && g_between)                      /* a picture between two ticks: nobody looks at the program's own list */
void HOOK_emit_tri_near(Cpu *c) { if (g_next && !g_rounded) put(c, A(0), A(1), A(2), 0); if (ONLY_OURS) BACKTO(0); ORIG_emit_tri_near(c); }

/* A ROUNDED MODEL ("Smooth Models"). The program puts the pieces of a curved triangle straight into its own list: here they are made once more, as
   smooth_emit_grid_cpu makes them. Its corners stand out of the flat triangle, but are hidden and hide as if they lay in it, or an eye drawn flat
   on a face would be buried: that goes to gx.vert as the way to the flat triangle along the line of sight. */
static void rounded(Cpu *c)                                  /* points, how fine, its three corners, their matrix, ..., may be put back */
{
    static u32 v; if (!v) v = heap_get(64 * VERTEX);
    const u32 pts = A(0), s = A(2), xform = A(3); const u32 tf = A(1); const int hold = !(A(8) & 255);
    const Cpu keep = *c;
    const u32 T = CALL(c, AT_smooth_table, tf), idx = CALL(c, AT_smooth_index, tf), tris = CALL(c, AT_smooth_tris, tf);
    c->eax = keep.eax; c->ecx = keep.ecx; c->edx = keep.edx;
    const u32 n = T ? L32(T) : 0; const u32 room = 81;       /* SMOOTH_MAX_GRID */
    if (!idx || n != (tf + 1) * (tf + 2) / 2 || n > 64) return;
    float q[3][3], pl[3], m[16];
    for (u32 k = 0; k < 9; ++k) q[k / 3][k % 3] = LF(s + 36 * (k / 3) + 4 * (k % 3));
    if (xform) memcpy(m, AT(xform), sizeof m);
    float far = 0;
    for (int k = 0; k < 3; ++k) { float l = 0; for (int i = 0; i < 3; ++i) { const float d = q[(k + 1) % 3][i] - q[k][i]; l += d * d; } far = fmaxf(far, l); }
    far = 0.2f * sqrtf(far);
    for (int i = 0; i < 3; ++i) { const int a = (i + 1) % 3, b = (i + 2) % 3; pl[i] = (q[1][a] - q[0][a]) * (q[2][b] - q[0][b]) - (q[1][b] - q[0][b]) * (q[2][a] - q[0][a]); }
    const float at = pl[0] * q[0][0] + pl[1] * q[0][1] + pl[2] * q[0][2], pn = sqrtf(pl[0] * pl[0] + pl[1] * pl[1] + pl[2] * pl[2]);
    for (u32 i = 0; i < n; ++i) {
        const u32 o = v + i * VERTEX; float p[3];
        const float x = LF(pts + 12 * i), y = LF(pts + 12 * i + 4), z = LF(pts + 12 * i + 8), w[3] = {LF(T + 4 + 4 * i), LF(T + 4 + 4 * (room + i)), LF(T + 4 + 4 * (2 * room + i))};
        if (xform) for (int k = 0; k < 3; ++k) p[k] = x * m[k] + y * m[4 + k] + z * m[8 + k] + m[12 + k]; else { p[0] = x; p[1] = y; p[2] = z; }
        float snap = 1; const float dn = pl[0] * p[0] + pl[1] * p[1] + pl[2] * p[2], d = sqrtf(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
        if (!hold && pn > 1e-12f && fabsf(dn) > 1e-6f * pn && at / dn > 0) snap = fminf(fmaxf(at / dn, 1 - far / fmaxf(d, 1e-6f)), 1 + far / fmaxf(d, 1e-6f)) * 1.0003f;
        float a[9] = {0}; u32 col = 0;                       /* a: nx ny nz u v and the colour's four */
        for (u32 k = 0; k < 3; ++k) {
            for (u32 j = 0; j < 5; ++j) a[j] += w[k] * LF(s + 36 * k + 12 + 4 * j);
            for (u32 j = 0; j < 4; ++j) a[5 + j] += w[k] * (float)(L32(s + 36 * k + 32) >> 8 * j & 255);
        }
        for (u32 j = 0; j < 4; ++j) col |= (u32)fminf(fmaxf(a[5 + j] + 0.5f, 0), 255) << 8 * j;
        SF(o, snap); SF(o + 4, 0); SF(o + 8, 0); SF(o + 12, -p[2]); SF(o + 16, a[3]); SF(o + 20, a[4]); S32(o + 24, col);
        SF(o + 28, p[0]); SF(o + 32, p[1]); SF(o + 36, p[2]); SF(o + 40, 1); SF(o + 44, a[0]); SF(o + 48, a[1]); SF(o + 52, a[2]);
    }
    for (u32 i = 0, like = 0; i < tris; ++i) {
        const u32 e = idx + 6 * i;
        if (!(like = put(c, v + VERTEX * L16(e), v + VERTEX * L16(e + 2), v + VERTEX * L16(e + 4), like))) return;
        S8(like + PLACE, L8(like + PLACE) | 4);
    }
}
/* Rounding is half of the work in a level full of fish, and the program rounds what is far away as finely as what is near. When there is no time for a
   picture to every refresh, what stands further away than this stays flat; it comes nearer until there is (HOOK_tick_picture). In the camera's units. */
enum { ROUND_NEAR = 60, ROUND_FAR = 600 };
static float g_round = ROUND_FAR;
void HOOK_smooth_fine(Cpu *c)                                /* into how many pieces an edge goes: three corners, policy, why not */
{
    const u32 why = A(4);
    ORIG_smooth_fine(c);
    if ((i32)c->eax < 2 || !g_next || g_round >= ROUND_FAR) return;
    float d = 0; for (u32 k = 0; k < 3; ++k) d += POS(12 + k) * POS(12 + k);         /* the model's place, not the triangle's: no gaps within one */
    if (d > g_round * g_round) { c->eax = 1; if (why) S32(why, 3); }
}
void HOOK_smooth_grid(Cpu *c) { if (vr()) S32(AT_smooth_defer, 0); ORIG_smooth_grid(c); }        /* never kept whole for the program's own graphics card */
void HOOK_smooth_grid_cpu(Cpu *c)
{
    if (g_next && !A(4)) rounded(c);                         /* with a state of its own: one from before, made for another use */
    if (ONLY_OURS) BACKTO(0);
    const int was = g_rounded; g_rounded = 1; ORIG_smooth_grid_cpu(c); g_rounded = was;
}
void HOOK_edges(Cpu *c) { if (vr()) S32(c->esp + 4, 0); ORIG_edges(c); }        /* the PC's edge smoothing works on a finished flat picture; the headset has its own */
void HOOK_gx_reset(Cpu *c)
{
    g_count[0] = 0;
    if (!g_between) { g_mine.n[0] = g_mine.from = g_mine.to = 0; g_new = !g_new; g_ghosts[g_new].n = 0; memset(g_ghosts[g_new].of, 0, sizeof g_ghosts[0].of); }
    ORIG_gx_reset(c); if (vr()) S32(AT_grad_quiet, 3);
}
/* a gradient cut into bands goes round emit_tri_near; the headset's shader has colours enough without */
void HOOK_grad_spec(Cpu *c) { ORIG_grad_spec(c); if (vr()) S32(AT_grad_quiet, 3); }
void HOOK_between_begin(Cpu *c)
{
    g_alpha = LF(c->esp + 4); g_between = 1; g_count[1] = g_mine.n[1] = 0;
    ORIG_between_begin(c);
    if (!c->eax) g_between = 0; else if (g_next) ghosts_between(g_alpha);
}
void HOOK_between_end(Cpu *c) { ORIG_between_end(c); g_between = 0; }
void HOOK_screen_begin(Cpu *c) { g_screen = 1; ORIG_screen_begin(c); }
void HOOK_screen_end(Cpu *c) { g_screen = 0; ORIG_screen_end(c); }

/* The camera of the picture that comes (world to view, 20.12); 0: no level, the picture belongs on a screen. */
static void level(u32 view, int kind)
{
    g_kind = view ? kind : 0;
    g_next = g_kind && vr();                   /* the first frame of a level has no list yet: its triangles came before this */
    if (!view) return;
    memcpy(g_view[0], g_view[1], sizeof g_view[0]); memcpy(g_view[1], AT(view), sizeof g_view[1]);
    const i32 *v = g_view[1];
    const float n = sqrtf((float)v[3] * (float)v[3] + (float)v[4] * (float)v[4] + (float)v[5] * (float)v[5]);
    for (int k = 0; n > 0 && k < 3; ++k) g_up[k] = (float)v[3 + k] / n;
}

/* ---------------------------------------------------------------- what the player can see by looking around (host/vr.cpp) */
enum { FLAGS = 0xb0, CLIP_DISTANCE = 0xbc, CAM_POS = 0x74 };
static u32 g_shown[4096]; static int g_shown_n, g_drawing;
static void draw_begin(void)
{
    if (g_drawing || !vr()) return;
    g_drawing = 1; g_shown_n = 0;
    for (u32 n = L32(AT_actors); n && g_shown_n < 4096; n = L32(n + 4)) {
        const u32 a = L32(n + 8), flags = L32(a + FLAGS);
        if ((flags & 0x2a) != 0x0a) continue;                                /* 0x20: its room is not shown at all */
        const double far = (i32)L32(a + CLIP_DISTANCE), x = (i32)L32(a + CAM_POS), y = (i32)L32(a + CAM_POS + 4), z = (i32)L32(a + CAM_POS + 8);
        if (x * x + y * y + z * z > far * far) continue;
        S32(a + FLAGS, flags & ~8u); g_shown[g_shown_n++] = a;
    }
}
static void draw_end(void) { if (g_drawing) while (g_shown_n) { const u32 a = g_shown[--g_shown_n]; S32(a + FLAGS, L32(a + FLAGS) | 8); } g_drawing = 0; }
void HOOK_camera_render(Cpu *c) { ORIG_camera_render(c); if (!g_flat) draw_begin(); }        /* every other Render comes after this */
/* Seen out of his own eyes the player's Mario is not drawn; his shadow is. The program goes through all of it: his hands' places come from there. */
void HOOK_player_body(Cpu *c)
{
    const u32 me = L8(AT_me);
    if (g_flat || !vr() || !vr_first() || L32(AT_cutscene) || me >= 16 || L32(AT_players + 4 * me) != A(0)) { ORIG_player_body(c); return; }
    g_mine.now = 1; g_mine.from = g_mine.n[0];
    ORIG_player_body(c);
    g_mine.now = 0; g_mine.to = g_mine.n[0];
}
void HOOK_actor_render(Cpu *c) { if (!g_flat) draw_begin(); ORIG_actor_render(c); }
/* Trees and a few more ask the clipper themselves: while drawing the answer is the distance, whichever way the thing lies. A tree
   close to the camera fades so as not to hide Mario: only one that is in front of it needs to. */
void HOOK_clip(Cpu *c)
{
    const u32 at = A(3);
    ORIG_clip(c);
    if (!g_drawing) return;
    const double x = (i32)L32(at), y = (i32)L32(at + 4), z = (i32)L32(at + 8), d = sqrt(x * x + y * y + z * z); const int whole = 0x2f000;
    c->eax = d < whole && !(z < 0 && x * x + y * y < z * z) ? (u32)whole : d < 2147483647.0 ? (u32)d : 0x7fffffffu;
}

/* the level loop calls this when everything of the tick is drawn, before the picture is made */
void HOOK_wipe_render(Cpu *c)
{
    draw_end();
    g_wipes[0] = g_wipes[1];                   /* a hole in a black sheet means nothing to two eyes: the headset darkens by how far it closed */
    g_wipes[1] = L32(AT_wipe_draw) ? 0x1000 - (i32)L32(AT_wipe_scale) / 0x20 : 0;
    ORIG_wipe_render(c);
    level(AT_level_view, L32(AT_cutscene) ? 2 : 1);
}
void HOOK_scene_tick(Cpu *c) { const int was = g_flat; g_flat = 1; ORIG_scene_tick(c); g_flat = was; }
void HOOK_gx_render(Cpu *c) { if (g_flat) level(0, 0); ORIG_gx_render(c); }

/* ---------------------------------------------------------------- the picture on the chip (host/gpu_host.cpp) */
typedef struct { u32 tris, count, fb, cover; i32 stride, w, h, clip[4], wdepth; u32 clear, filter, generation, toon_shade, toon_rgb, toon_blend, fog_on; float fog_wscale;
    i32 fog_shift; u32 fog_offset; float fog_rgb[3]; u32 fog_tab, retired; i32 nretired, keep; } Frame;                               /* PortGpuFrame */
typedef struct { i32 view[12]; float proj[2]; i32 kind, wipe, between; } Scene;                                                         /* PortVrScene */
typedef struct { u32 fb; i32 stride, w, h, dst[4], fade, white; } Show;                                                                 /* PortGpuCard */
typedef struct { u32 fb; i32 stride, w, h, fade, white, slot; } Compose;                                                                /* PortGpuCompose */
typedef struct { i32 slot, w, h, dst[4]; } Held;                                                                                        /* PortGpuShow */
typedef struct { u32 fb, cover; i32 stride, w, h, rect[4]; u32 outside; i32 fade, white; u32 mask; i32 mask_stride, shown3d, clear; } Settle; /* PortGpuSettle */
_Static_assert(sizeof(Frame) == 116 && sizeof(Scene) == 68 && sizeof(Settle) == 64, "port_host.h");
#define F(o) L32(f + (o))                                   /* GxGpuFrame of 1.3.6 */
enum { F_TRIS = 0, F_COUNT = 4, F_FB = 8, F_COVER = 0x10, F_STRIDE = 0x18, F_CW = 0x1C, F_CH = 0x20, F_PX = 0x24, F_PY = 0x28, F_PW = 0x2C, F_PH = 0x30, F_CLIP = 0x34,
    F_WDEPTH = 0x4C, F_FILTER = 0x50, F_GENERATION = 0x54, F_CLEAR = 0x58, F_TOON = 0x5C, F_FOG_ON = 0x68, F_FOG_RGB = 0x78, F_FOG_TAB = 0x84, F_FULL = 0x10C, F_PROBE = 0x110,
    F_PLANES = 0x114, F_AA = 0x11C, F_PRE_NEEDED = 0x120, F_PRE = 0x124, F_OUT = 0x128, F_KEEP = 0x12C, F_SETTLE = 0x130, F_OUTSIDE = 0x13C, F_NGRIDS = 0x144, F_PROBE_GRIDS = 0x150,
    F_LATE = 0x154, F_PROBE_DEFER = 0x15C, F_FINISH = 0x160, F_PRE_READ = 0x164, F_PRE_ARG = 0x168, F_NEW = 0x16C, F_END = 0x1A8 };
static struct { i32 fade, white; u32 mask; i32 mask_stride, shown3d, clear; } g_card, g_tick;      /* what the 2D says about the picture */
static int g_kept, g_kept_w, g_kept_h, g_ok[3], g_in_on, g_in_fade, g_in_white;
static int card_ok(void) { return (int)w2c_port_gpu_card_ok(NULL); }
static i32 low(i32 a, i32 b) { return a < b ? a : b; }
static i32 high(i32 a, i32 b) { return a > b ? a : b; }
static i32 fade256(i32 v) { return high(0, low(v, 4096)); }
#define AWAY(call) (win_leave(), r_ = (u32)(call), win_enter(), r_)          /* the others go on while the host works */

/* What shakes the game's camera is felt in both hands, as hard as it shakes: a ground pound, a hard landing, something big that comes down. */
void HOOK_shake(Cpu *c)
{
    const u32 now = c->ecx + 0x134;
    const i32 was = (i32)L32(now);
    ORIG_shake(c);
    if (vr() && (i32)L32(now) > was) xr_shake(0.8f * (float)(i32)L32(now) / 0xC000, 0.15f);
}
/* once a tick: a blow. Not the breath that runs out under water, which goes in small steps. */
static void hurt_feel(void)
{
    static i32 was;
    const u32 me = L8(AT_me);
    const i32 now = me < 16 ? (i16)L16(AT_health + 2 * me) : 0;
    if (was - now >= 0x100) xr_shake(0.7f, 0.2f);
    was = now;
}

/* Where the player's own Mario stands in the picture that comes, for the ways to see a level that go round him. */
static void mario_put(void)
{
    static float at[2][3]; static int there;
    const u32 me = L8(AT_me), body = me < 16 ? L32(AT_players + 4 * me) : 0;
    if (!body) { there = 0; return; }
    float f[3];
    if (!g_between) {
        hurt_feel();
        float p[3], d = 0;
        for (u32 k = 0; k < 3; ++k) p[k] = (float)(i32)L32(body + 0x5C + 4 * k) / 32768.0f;
        memcpy(at[0], at[1], sizeof at[0]);
        for (int k = 0; k < 3; ++k) { at[1][k] = ((float)g_view[1][k] * p[0] + (float)g_view[1][3 + k] * p[1] + (float)g_view[1][6 + k] * p[2] + (float)g_view[1][9 + k]) / 4096.0f; d += fabsf(at[1][k] - at[0][k]); }
        if (!there || d > 30) memcpy(at[0], at[1], sizeof at[0]);
        there = 1;
    } else if (!there) return;
    for (int k = 0; k < 3; ++k) f[k] = g_between ? at[0][k] + (at[1][k] - at[0][k]) * g_alpha : at[1][k];
    vr_mario(f);
}

static u32 draw(Cpu *c, u32 f)
{
    u32 r_;
    if (!f) return 0;
    if (F(F_SETTLE) == 1) {                                 /* the overlay is in fb: make it the finished picture, in place */
        if (!g_kept) return 0;
        const Settle s = {F(F_FB), F(F_COVER), (i32)F(F_STRIDE), (i32)F(F_CW), (i32)F(F_CH), {(i32)F(F_PX), (i32)F(F_PY), (i32)F(F_PW), (i32)F(F_PH)}, F(F_OUTSIDE),
                          g_card.fade, g_card.white, g_card.mask, g_card.mask_stride, g_card.shown3d, g_card.clear};
        memcpy(AT(g_at), &s, sizeof s);
        AWAY(w2c_port_gpu_settle(NULL, g_at));
        g_kept = 0; memset(&g_card, 0, sizeof g_card);
        if (F(F_OUT)) S32(F(F_OUT) + 4, 0);
        return r_ != 0;
    }
    if (F(F_PLANES) || F(F_SETTLE) || F(F_FINISH) || F(F_PROBE_GRIDS) || F(F_PROBE_DEFER)) return 0;
    const int whole = !F(F_PX) && !F(F_PY) && F(F_PW) == F(F_CW) && F(F_PH) == F(F_CH);
    if (F(F_PROBE)) {
        for (u32 o = F_NEW; o < F_END; o += 4) if (F(o)) return 0;            /* asks for something this does not know */
        return !F(F_FULL) ? 0 : F(F_KEEP) && card_ok() && !F(F_AA) && whole ? 3 : 2;
    }
    if (!F(F_FULL) || F(F_NGRIDS)) return 0;
    for (u32 o = F_NEW + 0x10; o < F_END; o += 4) { static u8 said[F_END]; if (F(o) && !said[o]++) fprintf(stderr, "[vr] a picture with %x at +%x\n", F(o), o); }
    if (F(F_KEEP) && (!card_ok() || F(F_AA) || F(F_PRE) || F(F_PRE_NEEDED) || !whole)) {
        static int said; if (!said++) fprintf(stderr, "[vr] a picture that was to stay on the chip is drawn by the processor: card %d aa %d pre %x %d whole %d\n", card_ok(), F(F_AA), F(F_PRE), F(F_PRE_NEEDED), whole);
        return 0;
    }
    g_kept = 0; memset(&g_card, 0, sizeof g_card);

    Frame g = {.tris = F(F_TRIS), .count = F(F_COUNT), .fb = F(F_FB), .cover = F(F_COVER), .stride = (i32)F(F_STRIDE), .w = (i32)F(F_CW), .h = (i32)F(F_CH), .wdepth = (i32)F(F_WDEPTH),
        .clear = F(F_CLEAR), .filter = F(F_FILTER), .generation = F(F_GENERATION), .toon_shade = F(F_TOON), .toon_rgb = F(F_TOON + 4), .toon_blend = F(F_TOON + 8),
        .fog_on = F(F_FOG_ON), .fog_wscale = LF(f + F_FOG_ON + 4), .fog_shift = (i32)F(F_FOG_ON + 8), .fog_offset = F(F_FOG_ON + 12), .fog_tab = f + F_FOG_TAB, .retired = g_at + KEEP_RETIRED,
        .keep = F(F_KEEP) != 0};
    const i32 px = (i32)F(F_PX), py = (i32)F(F_PY), px1 = px + (i32)F(F_PW), py1 = py + (i32)F(F_PH), *k = (const i32 *)AT(f + F_CLIP);
    const int none = k[2] <= k[0] || k[3] <= k[1];
    g.clip[0] = none ? px : high(k[0], px); g.clip[1] = none ? py : high(k[1], py); g.clip[2] = none ? px1 : low(k[2], px1); g.clip[3] = none ? py1 : low(k[3], py1);
    for (u32 i = 0; i < 3; ++i) g.fog_rgb[i] = LF(f + F_FOG_RGB + 4 * i);
    const u32 a[2] = {g.retired, 256};
    g.nretired = (i32)own(c, ORIG_gx_retired, 2, a);
    while (g_name_olds && g.nretired < 256) S32(g.retired + 4 * (u32)g.nretired++, g_name_old[--g_name_olds]);
    if (g_kind && g_count[g_between]) {
        if (vr()) { mario_put(); names_put(c); }
        Frame v = g; v.tris = g_list[g_between]; v.count = g_count[g_between];
        Scene s = {.proj = {g_proj[0], g_proj[1]}, .kind = g_kind, .wipe = g_wipes[1], .between = g_between};
        memcpy(s.view, g_view[1], sizeof s.view);
        if (g_between) {                                                     /* the host wants the level's up from it: this is near enough to the program's turn */
            for (int i = 0; i < 12; ++i) s.view[i] = g_view[0][i] + (i32)(((double)g_view[1][i] - g_view[0][i]) * g_alpha);
            s.wipe = g_wipes[0] + (i32)((float)(g_wipes[1] - g_wipes[0]) * g_alpha);
        }
        memcpy(AT(g_at + KEEP_FRAME), &v, sizeof v); memcpy(AT(g_at + KEEP_SCENE), &s, sizeof s);
        AWAY(w2c_port_vr_scene(NULL, g_at + KEEP_FRAME, g_at + KEEP_SCENE));
    } else if (vr()) vr_none();
    memcpy(AT(g_at), &g, sizeof g);
    if (!AWAY(w2c_port_gpu_draw(NULL, g_at))) return 0;
    const u32 out = F(F_OUT);
    if (g.keep) { g_kept = 1; g_kept_w = g.w; g_kept_h = g.h; if (out) S32(out + 0x10, 1); return 2; }
    if (F(F_LATE) && F(F_PRE_READ)) CALL(c, F(F_PRE_READ), F(F_PRE_ARG));     /* the clears, while the chip works */
    win_leave(); w2c_port_gpu_read(NULL, F(F_FB), F(F_COVER)); win_enter();
    return F(F_FULL) == 2 || out ? 2 : 1;
}
W(port_vr_draw, -1) { return draw(c, a[0]); }

void HOOK_gpu_configure(Cpu *c)
{
    if (!host_on() || !w2c_port_gpu_ready(NULL)) { ORIG_gpu_configure(c); return; }
    g_at = heap_get(KEEP_RETIRED + 4 * 256);
    for (int k = 0; k < 2 && vr(); ++k) g_list[k] = win_alloc(0, LIST * TRI, 0x3000, 4);
    S32(AT_gpu_on, 1); S32(AT_gpu_started, 1);
    const u32 f = win_function("port_vr_draw");
    own(c, ORIG_gx_set_gpu, 1, &f);
    BACKTO(0);
}

/* ---------------------------------------------------------------- the 2D over it, and the present */
#define MINE(name) if (!g_at) { ORIG_##name(c); return; }
/* RenderScale is only the 2D's here, which the processor puts together for every picture: 4 is as fine as the headset shows it, more only costs pictures */
static void scale4(Cpu *c) { if ((i32)c->eax > 4 && vr()) c->eax = 4; }
void HOOK_scale(Cpu *c) { ORIG_scale(c); scale4(c); }
void HOOK_scale_auto(Cpu *c) { ORIG_scale_auto(c); scale4(c); }
void HOOK_present_enabled(Cpu *c) { MINE(present_enabled) BACKTO(card_ok()); }
void HOOK_card_held(Cpu *c) { MINE(card_held) BACKTO(g_kept); }
void HOOK_card_fade(Cpu *c) { MINE(card_fade) if (g_kept) { g_card.fade = fade256((i32)A(0) * 256); g_card.white = A(1) != 0; } BACKTO(0); }
void HOOK_card_fade256(Cpu *c) { MINE(card_fade256) if (g_kept) { g_card.fade = fade256((i32)A(0)); g_card.white = A(1) != 0; } BACKTO(0); }
void HOOK_card_mask(Cpu *c) { MINE(card_mask) if (g_kept) { g_card.mask = A(0); g_card.mask_stride = (i32)A(1); g_card.shown3d = A(2) != 0; g_card.clear = A(3) != 0; } BACKTO(0); }
void HOOK_card_fade_recorded(Cpu *c) { MINE(card_fade_recorded) BACKTO(g_kept && g_card.fade > 0); }
/* what the PC's card does to the 2D between two ticks (moves.h); not its veil: a wipe is around the player, or dark (level) */
void HOOK_card_veil(Cpu *c) { MINE(card_veil) BACKTO(0); }
static void boxes(i32 (*to)[4], u32 at, int n) { memcpy(to, AT(at), 16 * (size_t)n); }
void HOOK_card_slide(Cpu *c)                    /* how many (-1: none), boxes, right, down */
{
    MINE(card_slide)
    const int n = A(1) && (i32)A(0) > 0 ? low((i32)A(0), 7) : 0;
    if (n) boxes(vr_moves.hud, A(1), n);
    for (int i = 0; i < n; ++i) { vr_moves.to[i][0] = (i32)L32(A(2) + 4 * (u32)i); vr_moves.to[i][1] = (i32)L32(A(3) + 4 * (u32)i); }
    vr_moves.slide = n;
    BACKTO(0);
}
void HOOK_card_shot(Cpu *c) { MINE(card_shot) BACKTO(0); }
void HOOK_between_cut(Cpu *c)                   /* the text box, what is open of it */
{
    MINE(between_cut)
    vr_moves.cut = A(0) && A(1);
    if (vr_moves.cut) { boxes(&vr_moves.outer, A(0), 1); boxes(&vr_moves.inner, A(1), 1); }
    BACKTO(0);
}
void HOOK_between_closing(Cpu *c) { MINE(between_closing) vr_moves.closing = A(0) != 0; BACKTO(0); }
void HOOK_between_glide(Cpu *c)                 /* how many, boxes, zones, right, down, bands or 0 */
{
    MINE(between_glide)
    const int n = A(1) && A(2) && A(3) && A(4) && (i32)A(0) > 0 ? low((i32)A(0), 3) : 0;
    if (n) { boxes(vr_moves.rect, A(1), n); boxes(vr_moves.zone, A(2), n); }
    for (int i = 0; i < n; ++i) {
        const u32 k = 4 * (u32)i;
        vr_moves.by[i][0] = (i32)L32(A(3) + k); vr_moves.by[i][1] = (i32)L32(A(4) + k); vr_moves.band[i] = A(5) ? (i32)L32(A(5) + k) : 0;
    }
    vr_moves.glide = n;
    BACKTO(0);
}
void HOOK_between_scroll(Cpu *c)                /* box, how far down */
{
    MINE(between_scroll)
    vr_moves.scroll = A(0) ? high(0, (i32)A(1)) : 0;
    if (vr_moves.scroll) boxes(&vr_moves.lines, A(0), 1);
    BACKTO(0);
}
void HOOK_between_veil(Cpu *c) { MINE(between_veil) BACKTO(0); }
void HOOK_between_patch(Cpu *c)                 /* box, pixels, stride */
{
    MINE(between_patch)
    vr_moves.patch = 0;
    if (!A(0) || !A(1)) BACKTO(0);
    boxes(&vr_moves.piece, A(0), 1);
    const i32 *r = vr_moves.piece, w = r[2] - r[0], h = r[3] - r[1], stride = (i32)A(2);
    if (w < 1 || h < 1 || w > stride || w > 4096 || h > 4096) BACKTO(0);
    static i32 have;
    if (have < w * h) { free(vr_moves.px); vr_moves.px = malloc(4 * (size_t)w * (size_t)h); have = vr_moves.px ? w * h : 0; }
    if (!have) BACKTO(0);
    for (i32 y = 0; y < h; ++y) memcpy(vr_moves.px + y * w, AT(A(1) + 4 * (u32)(y * stride)), 4 * (size_t)w);
    vr_moves.patch = 1;
    BACKTO(0);
}
void HOOK_between_fade(Cpu *c) { MINE(between_fade) g_in_on = 1; g_in_fade = fade256((i32)A(0) * 256); g_in_white = A(1) != 0; BACKTO(0); }
void HOOK_between_fade256(Cpu *c) { MINE(between_fade256) g_in_on = 1; g_in_fade = fade256((i32)A(0)); g_in_white = A(1) != 0; BACKTO(0); }
void HOOK_between_fade_off(Cpu *c) { MINE(between_fade_off) g_in_on = 0; BACKTO(0); }

/* a brightness mask limits the fade pixel by pixel: a headset's panel can do that, a flat picture is the processor's work */
static int masked(void) { if (!vr()) return g_card.mask != 0; w2c_port_vr_mask(NULL, g_card.mask, (u32)g_card.mask_stride, (u32)g_card.shown3d, (u32)g_card.clear); return 0; }
static u32 compose(u32 overlay, i32 stride, int slot, i32 fade, i32 white)
{
    u32 r_;
    if (!g_kept || !overlay) return 0;
    const Compose p = {overlay, stride, g_kept_w, g_kept_h, fade, white, slot};
    memcpy(AT(g_at), &p, sizeof p);
    return (g_ok[slot] = AWAY(w2c_port_gpu_compose(NULL, g_at)) != 0) ? (u32)slot : 0;
}
void HOOK_card_compose(Cpu *c)                  /* the tick's picture: its "view" is the number of the host's target */
{
    MINE(card_compose)
    g_ok[1] = g_ok[2] = 0;
    if (!card_ok() || masked()) BACKTO(0);
    g_tick = g_card;
    BACKTO(compose(A(0), (i32)A(1), 1, g_card.fade, g_card.white));
}
void HOOK_card_between(Cpu *c)
{
    MINE(card_between)
    g_ok[2] = 0;
    if (!card_ok() || !g_ok[1]) BACKTO(0);
    if (g_kept) g_card = g_tick;
    if (masked()) BACKTO(0);
    BACKTO(compose(A(0), (i32)A(1), 2, g_in_on ? g_in_fade : g_tick.fade, g_in_on ? g_in_white : g_tick.white));
}
void HOOK_card_view(Cpu *c) { MINE(card_view) const u32 s = A(0); BACKTO((s == 1 || s == 2) && g_ok[s] ? s : 0); }

void HOOK_present_card(Cpu *c)                  /* window, overlay, stride, w, h, x, y, w, h, ... */
{
    MINE(present_card)
    u32 r_;
    if (!g_kept || !A(1) || (i32)A(3) != g_kept_w || (i32)A(4) != g_kept_h || masked()) BACKTO(0);
    const Show s = {A(1), (i32)A(2), (i32)A(3), (i32)A(4), {(i32)A(5), (i32)A(6), (i32)A(7), (i32)A(8)}, g_card.fade, g_card.white};
    memcpy(AT(g_at), &s, sizeof s);
    BACKTO((i32)AWAY(w2c_port_gpu_present(NULL, g_at)) >= 0);
}
void HOOK_present_retained(Cpu *c)              /* window, view, w, h, x, y, w, h, ... */
{
    MINE(present_retained)
    u32 r_;
    const u32 slot = A(1);
    if ((slot != 1 && slot != 2) || !g_ok[slot]) BACKTO(0);
    const Held s = {(i32)slot, (i32)A(2), (i32)A(3), {(i32)A(4), (i32)A(5), (i32)A(6), (i32)A(7)}};
    memcpy(AT(g_at), &s, sizeof s);
    BACKTO((i32)AWAY(w2c_port_gpu_show(NULL, g_at)) >= 0);
}
void HOOK_present_frame(Cpu *c)                 /* window, pixels from the top, stride, w, h, x, y, w, h, ... */
{
    MINE(present_frame)
    const i32 dst[4] = {(i32)A(5), (i32)A(6), (i32)A(7), (i32)A(8)};
    host_show(A(1), A(3), A(4), (i32)A(2) * 4, dst);
    BACKTO(1);
}
/* What the program writes itself, two sheets: 0 the names of other players (under the 2D), 1 chat, player list and such (over everything). The host lays them over the 2D (vr.c, texts). */
static struct { u32 at, serial; i32 stride, h, rect[4]; int live; } g_text[2];
static void text_off(u32 k) { static const i32 none[4]; g_text[k].live = 0; if (vr()) w2c_port_vr_text(NULL, k, 0, 0, none); }
void HOOK_text_ready(Cpu *c) { MINE(text_ready) BACKTO(vr() && g_kept); }
void HOOK_text_begin(Cpu *c)                    /* sheet, stride, rows: an empty sheet */
{
    MINE(text_begin)
    const u32 k = A(0); const i32 stride = (i32)A(1), h = (i32)A(2);
    if (k > 1 || stride < 1 || h < 1 || stride > 4096 || h > 4096 || !vr() || !g_kept) BACKTO(0);
    const i32 *r = g_text[k].rect;
    if (g_text[k].stride != stride || g_text[k].h != h) {
        const u32 at = win_alloc(0, 4u * (u32)stride * (u32)h, 0x3000, 4);       /* shortcut: the old one stays; the program has one size */
        if (!at) BACKTO(0);
        g_text[k].at = at; g_text[k].stride = stride; g_text[k].h = h;
    } else for (i32 y = r[1]; y < r[3]; ++y) memset(AT(g_text[k].at + 4u * (u32)(y * stride + r[0])), 0, 4u * (size_t)(r[2] - r[0]));
    memset(g_text[k].rect, 0, sizeof g_text[k].rect);
    text_off(k);
    BACKTO(g_text[k].at);
}
void HOOK_text_end(Cpu *c)                      /* sheet, the box drawn in, a box per row, tick */
{
    MINE(text_end)
    const u32 k = A(0);
    if (k > 1 || !g_text[k].at || !A(1)) BACKTO(0);
    i32 *r = g_text[k].rect; const i32 *b = (const i32 *)AT(A(1));
    r[0] = high(0, b[0]); r[1] = high(0, b[1]); r[2] = low(g_text[k].stride, b[2]); r[3] = low(g_text[k].h, b[3]);
    if (r[2] <= r[0] || r[3] <= r[1]) memset(r, 0, 16);
    g_text[k].live = 1; g_text[k].serial = A(3);
    if (vr()) w2c_port_vr_text(NULL, k, g_text[k].at, (u32)g_text[k].stride, r);
    BACKTO(1);
}
void HOOK_text_boxes(Cpu *c)                    /* sheet, boxes, how many: after the names were written, one box each */
{
    MINE(text_boxes)
    if (!A(0) && vr() && g_kind && g_text[0].at)
        for (u32 i = 0; i < A(2); ++i) {
            const i32 *b = (const i32 *)AT(A(1) + 16 * i), box[4] = {high(0, b[0]), high(0, b[1]), low(g_text[0].stride, b[2]), low(g_text[0].h, b[3])};
            name_take(g_text[0].at, g_text[0].stride, box);
        }
    BACKTO(0);
}
/* ITS MESSAGES AND THE DEBUG MENU go straight into the finished picture, which then is a flat one as long as they are there. In a level they go onto
   the sheet of the chat, which is written on every tick before them. */
static u32 g_sheet;                             /* its OvlSurface: pixels, stride, 1 + which sheet, box, rows */
void HOOK_sheet_begin(Cpu *c)                   /* where the answer goes, sheet, the picture */
{
    const u32 out = A(0), k = A(1);
    ORIG_sheet_begin(c);
    if (!g_sheet) g_sheet = heap_get(20);
    if (k == 1) memcpy(AT(g_sheet), AT(out), 20);
}
void HOOK_sheet_end(Cpu *c) { ORIG_sheet_end(c); }
static void on_sheet(Cpu *c, void (*f)(Cpu *))
{
    if (!vr() || !g_kept || !g_kind || !g_text[1].live || !g_sheet || L32(g_sheet + 8) != 2 || L32(A(0) + 8)) { f(c); return; }
    own(c, f, 1, &g_sheet);
    own(c, ORIG_sheet_end, 1, &g_sheet);
    BACKTO(0);
}
void HOOK_toast(Cpu *c) { on_sheet(c, ORIG_toast); }
void HOOK_menu(Cpu *c) { if (L32(AT_menu_on)) on_sheet(c, ORIG_menu); else ORIG_menu(c); }        /* its other pages want a picture of the window's size */
void HOOK_text_reset(Cpu *c) { MINE(text_reset) text_off(0); text_off(1); BACKTO(0); }
void HOOK_text_apply(Cpu *c) { MINE(text_apply) BACKTO(0); }
void HOOK_text_pin(Cpu *c) { MINE(text_pin) BACKTO(0); }          /* "keep it as it is": then it is written again */
void HOOK_text_pinned(Cpu *c) { MINE(text_pinned) BACKTO(0); }
void HOOK_tag_put(Cpu *c) { MINE(tag_put) BACKTO(1); }            /* a name as a sprite: the program writes ticks from its own copy */
void HOOK_tag_size(Cpu *c) { MINE(tag_size) BACKTO(0); }          /* and has no sprites for the pictures between */
void HOOK_tag_draw(Cpu *c) { MINE(tag_draw) BACKTO(0); }
void HOOK_present_repeat_skip(Cpu *c) { MINE(present_repeat_skip) BACKTO(0); }

/* EVERY REFRESH A PICTURE OF ITS OWN. After a tick's work the program draws the pictures between two ticks when it finds a moment for one, each for that moment:
   two to four of them, at uneven steps. The headset takes one from the row (vr.c) at every refresh, so here a tick makes as many as it has refreshes, at even
   steps, at once. The row is the slack for a tick that takes longer. */
void HOOK_tick_picture(Cpu *c)
{
    ORIG_tick_picture(c);
    int64_t last, period = 0; int waiting;
    if (!vr() || !g_kept || !g_kind || !L32(AT_tick_waits) || (xr_refresh(&last, &period, &waiting), period <= 0) || !x86_call(c, AT_tick_owns, 0, NULL)) return;
    static int alone; if (!alone) { alone = 1; win_core(7); }
    const double len = (double)L64(AT_tick_len) / 1e7, spent = (double)(i64)(win_now() - L64(AT_tick_t0)) / 1e7;
    int n = (int)(len * 1e9 / (double)period + 0.5);
    double cost; memcpy(&cost, AT(AT_tick_cost), 8);
    /* The pictures in the row are shown meanwhile: half of that time may be used too. The next tick then starts later and waits less. */
    const double slack = (double)waiting * (double)period / 2e9;
    const double need = (spent + 1.04e-3 * cost * (n - 1)) / len;             /* of the time there is */
    if (need > 0.95) g_round = fmaxf(ROUND_NEAR, g_round * 0.94f);
    else if (need < 0.8) g_round = fminf(ROUND_FAR, g_round * 1.005f);
    if (n < 2 || n > 8 || need * len > len + slack) return;   /* no room: the program's own way */
    static int full; full = waiting > 1 ? full + 1 : 0;
    if (full > 60) { full = 0; --n; }                                         /* two seconds with more in the row than it needs: one less, so what is seen is newer */
    for (int k = 1; k < n; ++k) {
        const double at = (double)k / n; u32 a[2]; memcpy(a, &at, 8);
        x86_call(c, AT_tick_alpha, 2, a);
    }
    S32(AT_tick_shown, 0);                                                    /* or it asks whether there is time for the tick's own */
    S32(AT_tick_waits, 0);
    CALL(c, AT_tick_plain, g_at + KEEP_SCENE + 128, 0, 0);
}
