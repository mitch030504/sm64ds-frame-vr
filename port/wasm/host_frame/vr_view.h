/* port/wasm/host_frame/vr_view.h -- where the player's eyes are in the game's world. Only arithmetic: vr_test.c checks it. */
#ifndef VR_VIEW_H
#define VR_VIEW_H
#include <stdint.h>

#define VR_UNITS 13.0f                             /* of the game's 3D space to a metre: Mario is as tall as in sm64-vr (161 of 104 to a metre, an eighth of that here) */

#define VR_SMALL 16.0f                             /* the level on the table: so many times smaller */
#define VR_DISC 0.7f                               /* metres: as much of it is there, around Mario */

#define VR_SCREEN 60.0f                            /* units away: what lies on the screen itself in a cutscene. shortcut: one distance for all, take it from the picture if close-ups are hard to look at */

/* one eye: turned by q (x y z w) and at pos, metres, seen from where the player sat down; the tangents of what it sees */
typedef struct { float q[4], pos[3], left, right, up, down; } VrEye;

/* From the game camera's space (x right, y up, looking down -z) to this eye's picture, column by column. The player rides on
   the game camera and looks where it looks, but the world stays level: view is the camera's matrix (PortVrScene). */
void vr_eye_clip(float out[16], const int32_t view[12], const VrEye *e, float units);
/* The picture for one eye (side -1 left, 1 right) of a screen `wide` metres wide that has the game camera's view with depth: what is
   `far` units away is on the screen, what is further away is behind it. ipd: metres between the eyes. */
void vr_screen_clip(float out[16], const float proj[2], int side, float ipd, float wide, float far);
/* the level frame in the camera's space: rows right, up, back */
void vr_level(const int32_t view[12], float r[3][3]);
/* 1: the triangle is above or below the point `eye`, and *h is how much higher it is there, measured along `up` */
int vr_floor(const float t[3][3], const float up[3], const float eye[3], float *h);
typedef struct { float at; double since, from; } VrCalm;
int vr_calm(VrCalm *c, float heading, double now);          /* a head that has just come into the game: 1 when it has looked the same way for half a second, or after 4 seconds */
float vr_ground(float below, float over, float most);   /* the highest floor under the head (-1e6: none), or, with the head inside a hill, the lowest one over it */
/* How the player likes to see a level, and what that makes of an eye. RIDE: on the game's camera. TABLE: the level is small and stands before them.
   MARIO: out of Mario's eyes. turn: 0 with the game's camera, or in steps of so many degrees. size: of the world, per cent. */
enum { VR_RIDE, VR_TABLE, VR_MARIO };
typedef struct { int view, turn, edges, size; } VrWish;
typedef struct { float yaw, k, at[3]; } VrRig;     /* an eye is turned by yaw, then its place, k times as far out, counts from `at`: metres in the camera's level frame */
float vr_heading(const int32_t view[12]);          /* which way the game's camera looks, radians to the left */
float vr_snap(float held, float is, int step);     /* the heading shown: held, until the camera's is too far from it */
float vr_wrap(float a);                            /* -pi..pi */
/* feet: Mario's, in the camera's space; NULL: nobody there, then it is a plain ride. shown: the heading that is to be seen */
void vr_rig(VrRig *r, const int32_t view[12], const float *feet, float shown, const VrWish *w);
void vr_rig_eye(VrEye *e, const VrRig *r);
/* how the fades add up: clip matrices are followed by rgb to add and what to multiply with first (GxTarget) */
void vr_fade(float out[4], float fade, int white, float dark);
#endif
