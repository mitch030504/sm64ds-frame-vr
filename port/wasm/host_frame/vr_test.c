/* cc vr_test.c vr_view.c -lm -o /var/tmp/vr_test && /var/tmp/vr_test : where a few points land in each eye */
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdio.h>

#include "vr_view.h"

static float at[3];                /* x and y on the picture, -1..1, y down; depth */
static void see(const float m[16], float x, float y, float z)
{
    float c[4];
    for (int i = 0; i < 4; ++i) c[i] = m[i] * x + m[4 + i] * y + m[8 + i] * z + m[12 + i];
    at[0] = c[0] / c[3]; at[1] = c[1] / c[3]; at[2] = c[3];
}
#define NEAR(a, b) assert(fabsf((a) - (b)) < 1e-3f)   /* the camera has 12 bits */

int main(void)
{
    const float s = sinf(0.5f), c = cosf(0.5f);
    const int32_t flat[12] = {4096, 0, 0, 0, 4096, 0, 0, 0, 4096};
    /* the camera looks 0.5 rad down: up in its space leans towards it */
    const int32_t down[12] = {4096, 0, 0, 0, (int32_t)(4096 * c), (int32_t)(4096 * s), 0, (int32_t)(-4096 * s), (int32_t)(4096 * c)};
    VrEye e = {{0, 0, 0, 1}, {0, 0, 0}, -1, 1, 1, -1};
    float m[16], n[16];
    vr_eye_clip(m, flat, &e, 10);
    see(m, 0, 0, -50); NEAR(at[0], 0); NEAR(at[1], 0); NEAR(at[2], 50);
    see(m, 50, 50, -50); NEAR(at[0], 1); NEAR(at[1], -1);                     /* right, and up is up */
    e.pos[0] = 1;                                                              /* a metre to the right: things move left by 10 units */
    vr_eye_clip(m, flat, &e, 10); see(m, 10, 0, -50); NEAR(at[0], 0);
    e.pos[0] = 0; e.pos[2] = -1;                                               /* a metre ahead */
    vr_eye_clip(m, flat, &e, 10); see(m, 0, 0, -50); NEAR(at[2], 40);
    e.pos[2] = 0; e.q[1] = sinf(0.25f); e.q[3] = cosf(0.25f);                  /* the head turns 0.5 rad left */
    vr_eye_clip(m, flat, &e, 10); see(m, -50 * s, 0, -50 * c); NEAR(at[0], 0);
    e.q[1] = 0; e.q[0] = sinf(-0.25f);                                         /* looks 0.5 down, as the game camera does: the same picture */
    vr_eye_clip(m, down, &e, 10); see(m, 0, 0, -50); NEAR(at[1], 0); NEAR(at[0], 0); NEAR(at[2], 50);
    e.q[0] = 0; e.q[3] = 1;                                                    /* a level head: what the camera looks at is below */
    vr_eye_clip(m, down, &e, 10); see(m, 0, 0, -50); NEAR(at[1], tanf(0.5f));
    const float half[2] = {1, 1.333f};
    vr_screen_clip(m, half, -1, 0.064f, 3.6f, 60); vr_screen_clip(n, half, 1, 0.064f, 3.6f, 60);
    see(m, 0, 0, -60); const float l0 = at[0]; see(n, 0, 0, -60); NEAR(l0, at[0]);
    see(m, 0, 0, -1e6f); const float l1 = at[0]; see(n, 0, 0, -1e6f); assert(at[0] > l1 && at[0] - l1 < 2 * 0.064f / 3.6f);   /* behind the screen, the eyes never part */
    see(m, 0, 0, -30); const float l2 = at[0]; see(n, 0, 0, -30); assert(at[0] < l2);                                          /* in front of it */
    float f[4];
    vr_fade(f, 0, 0, 0); NEAR(f[3], 1); vr_fade(f, 1, 1, 0); NEAR(f[0], 1); NEAR(f[3], 0); vr_fade(f, 1, 1, 1); NEAR(f[0], 0);
    /* the floor 3 below the eye, a wall, a floor beside it; with a tilted camera too */
    const float floor3[3][3] = {{-9, -3, 9}, {9, -3, 9}, {0, -3, -20}}, wall[3][3] = {{-9, -9, -1}, {9, -9, -1}, {0, 20, -1}}, up0[3] = {0, 1, 0}, eye0[3] = {0, 0, 0}, away[3] = {30, 0, 0};
    float h = 0, r[3][3], leant[3][3];
    assert(vr_floor(floor3, up0, eye0, &h)); NEAR(h, -3);
    assert(!vr_floor(wall, up0, eye0, &h) && !vr_floor(floor3, up0, away, &h));
    vr_level(down, r);
    for (int i = 0; i < 3; ++i) for (int k = 0; k < 3; ++k) leant[i][k] = floor3[i][0] * r[0][k] + floor3[i][1] * r[1][k] + floor3[i][2] * r[2][k];
    assert(vr_floor(leant, r[1], eye0, &h)); NEAR(h, -3);
    assert(vr_ground(-3, 1, 9) == -3 && vr_ground(-1e6f, 1, 9) == 1 && vr_ground(-1e6f, 10, 9) == -1e6f && vr_ground(-1e6f, 1e6f, 9) == -1e6f);   /* ... inside a hill; under a roof */
    /* the ways to see a level: Mario stands 6 right, 26 down, 65 ahead of a camera that looks 0.5 to the left and 0.5 down */
    const float sy = sinf(0.5f), cy = cosf(0.5f);
    int32_t both[12] = {0};                                                    /* world to camera, by columns: the turn, then the tilt */
    const float turn[3][3] = {{cy, 0, sy}, {0, 1, 0}, {-sy, 0, cy}}, tilt[3][3] = {{1, 0, 0}, {0, c, s}, {0, -s, c}};
    for (int i = 0; i < 3; ++i) for (int k = 0; k < 3; ++k) { float v = 0; for (int j = 0; j < 3; ++j) v += turn[i][j] * tilt[j][k]; both[3 * i + k] = (int32_t)lroundf(4096 * v); }
    NEAR(vr_heading(both), 0.5f); NEAR(vr_heading(down), 0);
    float feet[3]; vr_level(both, r);
    for (int k = 0; k < 3; ++k) feet[k] = 6 * r[0][k] - 26 * r[1][k] - 65 * r[2][k];
    VrRig g; VrWish w = {VR_RIDE, 0, 0, 100};
    const VrEye rest = {{0, 0, 0, 1}, {0.1f, 0.2f, -0.3f}, -1, 1, 1, -1};
#define LOOK(yaw) (e = rest, vr_rig(&g, both, feet, yaw, &w), vr_rig_eye(&e, &g), vr_eye_clip(m, both, &e, VR_UNITS), see(m, feet[0], feet[1], feet[2]))
    LOOK(0.5f); for (int i = 0; i < 3; ++i) NEAR(e.pos[i], rest.pos[i]);       /* nothing asked for: as it was */
    const float x0 = at[0], y0 = at[1], d0 = at[2];
    LOOK(0.9f); NEAR(g.yaw, 0.4f); assert(fabsf(at[0] - x0) < 0.03f && fabsf(at[1] - y0) < 0.03f && fabsf(at[2] - d0) < 2);     /* round Mario: they stay where they were */
    w.view = VR_TABLE; e = rest;
    LOOK(0.9f); NEAR(at[2], (0.75f - 0.3f) * VR_SMALL * VR_UNITS); NEAR(at[1], (0.45f + 0.2f) / (0.75f - 0.3f)); NEAR(at[0], -0.1f / 0.45f);
    w.view = VR_MARIO; LOOK(0.5f); NEAR(at[2], -0.3f * VR_UNITS); NEAR(e.pos[1] * VR_UNITS, -26 + (1.4f + 0.2f) * VR_UNITS);
    vr_rig(&g, both, NULL, 2, &w); NEAR(g.yaw, 0); NEAR(g.at[1], 0);
    NEAR(vr_snap(0, 0.25f, 30), 0); NEAR(vr_snap(0, 0.33f, 30), 0.5236f); NEAR(vr_snap(3.1f, -3.0f, 30), 3.1f); NEAR(vr_snap(0, 2, 30), 2); NEAR(vr_snap(0, 0.1f, 0), 0.1f);
    VrCalm q = {0};                                                            /* turns for a second, then looks one way, across the back */
    for (int i = 0; i < 10; ++i) assert(!vr_calm(&q, 0.2f * (float)i, 1 + 0.1 * i));
    assert(!vr_calm(&q, 3.13f, 2.1) && !vr_calm(&q, -3.13f, 2.5) && vr_calm(&q, 3.14f, 2.7));
    q = (VrCalm){0}; int until = 0; while (!vr_calm(&q, 0.5f * (float)until, 1 + 0.1 * until)) ++until;
    assert(until >= 39 && until <= 42);                                        /* never still: 4 seconds */
    puts("vr_view: ok");
    return 0;
}
