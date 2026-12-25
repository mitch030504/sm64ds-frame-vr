/* port/wasm/host_frame/vr.h -- the pictures the game hands over for the headset: made by the module's thread, drawn by
 * xr.c's, as often as the headset asks. */
#ifndef HOST_FRAME_VR_H
#define HOST_FRAME_VR_H
#include <stdint.h>

#include "gx_vk.h"
#include "vr_view.h"

typedef struct {                   /* PortVrScene, word for word */
    int32_t view[12];
    float proj[2];
    int32_t kind, wipe, between;
} VrScene;
enum { VR_FLAT, VR_PLAY, VR_CUTSCENE };            /* VrScene.kind; VR_FLAT: the newest picture is a flat one */

typedef struct {
    GxScene *scene;                /* NULL with VR_FLAT */
    int kind;
    int32_t view[12];
    float proj[2], fade, dark;     /* 0..1: the game's own fade, a level's wipe */
    int white;
    float ground;                  /* metres: how high the ground is under the player's head, seen from the game camera; far below: none */
    float feet[3];                 /* Mario's, in the game camera's space */
    int mario;                     /* he is there */
    unsigned serial;               /* one more for every picture that was put up */
} VrPicture;
extern VrWish vr_wish;             /* how the player likes to see it: xr.c's, read by all */
void vr_mario(const float feet[3]);        /* goes with the next vr_scene */
/* the eyes of a picture, as the wish has them, into clip (GX_CLIP); rush: 0..1, how fast the picture moves. 1: the level stands on a table, without its sky */
int vr_eyes(float clip[GX_CLIP], VrRig *rig, const VrPicture *p, float rush, uint32_t w, uint32_t h);
void vr_head(const float at[3]);   /* where the head is now, metres from where the player sat down */

/* The newest picture. frame counts the caller's frames; those before `done` have left the chip. The scene stays as it is
   until the frame it was taken for is done. */
void vr_take(VrPicture *out, uint64_t frame, uint64_t done, int unseen);
int vr_waiting(void);              /* pictures that are not up yet */
void vr_flat(void);                /* a flat picture was shown */
void vr_report(void);              /* a line about the pictures since the last one */
#endif
