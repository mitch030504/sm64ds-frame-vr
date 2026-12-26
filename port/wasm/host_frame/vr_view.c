/* port/wasm/host_frame/vr_view.c -- see vr_view.h */
#include <math.h>
#include <string.h>

#include "vr_view.h"

static float unit(float v[3])
{
    const float n = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    for (int i = 0; n > 0 && i < 3; ++i) v[i] /= n;
    return n;
}

void vr_level(const int32_t view[12], float r[3][3])
{
    float *x = r[0], *y = r[1], *z = r[2];
    for (int i = 0; i < 3; ++i) y[i] = (float)view[3 + i];            /* the world's up */
    if (unit(y) == 0) { y[1] = 1; }
    /* straight down or up: what is up on the picture is ahead */
    const int steep = fabsf(y[2]) > 0.999f;
    const float back[3] = {0, steep ? (y[2] > 0 ? -1.0f : 1.0f) : 0, steep ? 0 : 1};
    const float d = back[0] * y[0] + back[1] * y[1] + back[2] * y[2];
    for (int i = 0; i < 3; ++i) z[i] = back[i] - d * y[i];
    unit(z);
    x[0] = y[1] * z[2] - y[2] * z[1];
    x[1] = y[2] * z[0] - y[0] * z[2];
    x[2] = y[0] * z[1] - y[1] * z[0];
}

void vr_eye_clip(float out[16], const int32_t view[12], const VrEye *e, float units)
{
    float r[3][3], m[3][4];
    vr_level(view, r);
    const float x = e->q[0], y = e->q[1], z = e->q[2], w = e->q[3];
    /* the eye's own axes in the level frame */
    const float a[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y)},
                           {2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x)},
                           {2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y)}};
    for (int i = 0; i < 3; ++i) {
        for (int k = 0; k < 3; ++k) m[i][k] = a[i][0] * r[0][k] + a[i][1] * r[1][k] + a[i][2] * r[2][k];
        m[i][3] = -units * (a[i][0] * e->pos[0] + a[i][1] * e->pos[1] + a[i][2] * e->pos[2]);
    }
    const float wide = e->right - e->left, high = e->up - e->down;
    for (int k = 0; k < 4; ++k) {
        out[4 * k] = (2 * m[0][k] + (e->right + e->left) * m[2][k]) / wide;
        out[4 * k + 1] = -(2 * m[1][k] + (e->up + e->down) * m[2][k]) / high;
        out[4 * k + 2] = 0;
        out[4 * k + 3] = -m[2][k];
    }
}

void vr_screen_clip(float out[16], const float proj[2], int side, float ipd, float wide, float far)
{
    /* the furthest things are half an eye distance apart on the screen: easy to look at, never wider than the eyes */
    const float to = (float)side * 0.5f * ipd / wide;
    memset(out, 0, 16 * sizeof *out);
    out[0] = proj[0];
    out[5] = -proj[1];
    out[11] = -1;
    out[8] = -to;                  /* times w: what is far away moves with the eye */
    out[12] = -to * far;           /* and what is `far` away does not */
}

void vr_fade(float out[4], float fade, int white, float dark)
{
    const float left = 1 - dark;
    out[0] = out[1] = out[2] = white ? fade * left : 0;
    out[3] = (1 - fade) * left;
}

int vr_calm(VrCalm *c, float heading, double now)
{
    if (!c->from) c->from = now;
    if (!c->since || fabsf(remainderf(heading - c->at, 6.2831853f)) > 0.09f) { c->at = heading; c->since = now; }
    return now - c->since > 0.5 || now - c->from > 4;
}
float vr_ground(float below, float over, float most) { return below > -1e6f || over > most ? below : over; }
int vr_floor(const float t[3][3], const float up[3], const float eye[3], float *h)
{
    float e[2][3], d[3], n[3], s[3], q[3];
    for (int i = 0; i < 3; ++i) { e[0][i] = t[1][i] - t[0][i]; e[1][i] = t[2][i] - t[0][i]; s[i] = eye[i] - t[0][i]; }
    for (int i = 0; i < 3; ++i) {
        const int j = (i + 1) % 3, k = (i + 2) % 3;
        n[i] = e[0][j] * e[1][k] - e[0][k] * e[1][j];
        d[i] = up[j] * e[1][k] - up[k] * e[1][j];
        q[i] = s[j] * e[0][k] - s[k] * e[0][j];
    }
    const float det = e[0][0] * d[0] + e[0][1] * d[1] + e[0][2] * d[2], size = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (fabsf(det) <= 0.2f * size) return 0;       /* a wall, or nothing at all */
    const float u = (s[0] * d[0] + s[1] * d[1] + s[2] * d[2]) / det, v = (up[0] * q[0] + up[1] * q[1] + up[2] * q[2]) / det;
    if (u < 0 || v < 0 || u + v > 1) return 0;
    *h = (e[1][0] * q[0] + e[1][1] * q[1] + e[1][2] * q[2]) / det;
    return 1;
}

#define PI 3.14159265f
float vr_wrap(float a) { return a - 2 * PI * floorf((a + PI) / (2 * PI)); }

float vr_heading(const int32_t view[12])
{
    float r[3][3], b[3];
    vr_level(view, r);
    for (int i = 0; i < 3; ++i) b[i] = (float)view[3 * i] * r[2][0] + (float)view[3 * i + 1] * r[2][1] + (float)view[3 * i + 2] * r[2][2];
    return atan2f(b[0], b[2]);
}

float vr_snap(float held, float is, int step)
{
    const float s = (float)step * PI / 180, d = vr_wrap(is - held);
    if (step <= 0 || fabsf(d) > 2.5f * s) return is;                    /* the camera is somewhere else altogether */
    return fabsf(d) > 0.6f * s ? vr_wrap(held + copysignf(s, d)) : held;
}

static void turned(float v[3], float a) { const float c = cosf(a), s = sinf(a), x = v[0]; v[0] = x * c + v[2] * s; v[2] = -x * s + v[2] * c; }

void vr_rig(VrRig *r, const int32_t view[12], const float *feet, float shown, const VrWish *w)
{
    float f[3], l[3][3];
    *r = (VrRig){0, 100.0f / (float)(w->size > 0 ? w->size : 100), {0, 0, 0}};
    if (!feet) return;
    vr_level(view, l);
    for (int i = 0; i < 3; ++i) f[i] = (l[i][0] * feet[0] + l[i][1] * feet[1] + l[i][2] * feet[2]) / VR_UNITS;
    r->yaw = vr_wrap(shown - vr_heading(view));
    float back[3] = {-f[0], -f[1], -f[2]};                              /* RIDE: the camera's place, gone round Mario */
    if (w->view == VR_TABLE) { r->k *= VR_SMALL; back[0] = 0; back[1] = 0.45f * r->k; back[2] = 0.75f * r->k; }        /* Mario's feet: this far below the eyes and before them */
    if (w->view == VR_MARIO) { back[0] = back[2] = 0; back[1] = 1.4f; }
    turned(back, r->yaw);
    for (int i = 0; i < 3; ++i) r->at[i] = f[i] + back[i];
}

void vr_rig_eye(VrEye *e, const VrRig *r)
{
    const float c = cosf(r->yaw / 2), s = sinf(r->yaw / 2), x = e->q[0], y = e->q[1], z = e->q[2], w = e->q[3];
    e->q[0] = c * x + s * z; e->q[1] = c * y + s * w; e->q[2] = c * z - s * x; e->q[3] = c * w - s * y;
    for (int i = 0; i < 3; ++i) e->pos[i] *= r->k;
    turned(e->pos, r->yaw);
    for (int i = 0; i < 3; ++i) e->pos[i] += r->at[i];
}
