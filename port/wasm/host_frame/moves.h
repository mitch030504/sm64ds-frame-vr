/* port/wasm/host_frame/moves.h -- what the game's own card does to the 2D of one picture: pieces that slide between two ticks, or on and off the screen.
 * The rules are Tango's (port/hal/gpu_raster.cpp, cp_compose_inter). Rectangles are x1 y1 x2 y2 in pixels. */
#ifndef HOST_FRAME_MOVES_H
#define HOST_FRAME_MOVES_H
#include <stdint.h>

typedef struct {
    int glide, rect[3][4], zone[3][4], by[3][2], band[3];    /* counters and power meter between two ticks; zone: emptied first; band: a meter that rises over the edge */
    int scroll, lines[4];                                    /* a text box's lines, this far down */
    int patch, piece[4];                                     /* the map: other pixels there */
    uint32_t *px;
    int slide, hud[7][4], to[7][2];                          /* the counters on their way on or off the screen; a tick's picture has these too */
    int cut, outer[4], inner[4], closing;                    /* a text box that opens or closes: nothing of it outside inner */
} Moves;
extern Moves vr_moves;                                       /* for the pictures composed from now on */

int moves_any(const Moves *m, int between, int fade);
/* the rows it reads or changes in a picture h high: *y0 and *y1 grow to hold them */
void moves_rows(const Moves *m, int between, int fade, int h, int *y0, int *y1);
/* px: w x h, the tick's 2D, 0 where there is none; mask: its brightness mask or NULL, both changed in place, only moves_rows are looked at; before: the first rows (h / 8) of the tick before, or NULL */
void moves_do(const Moves *m, int between, int fade, uint32_t *px, uint8_t *mask, int w, int h, const uint32_t *before);
#endif
