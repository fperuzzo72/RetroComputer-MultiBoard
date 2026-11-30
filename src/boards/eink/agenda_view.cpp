/* agenda_view.cpp - see agenda_view.h. Only in a build with the Agenda
 * (lib/agenda), which brings kindle/scale.h. */
#if HAVE_MACHINE_AGENDA
#include "agenda_view.h"

#include <stdlib.h>
#include <string.h>

#include "canvas.h"
#include "kindle/scale.h"

static KindleScale scale;
static uint8_t *grey;   /* AGENDA_VIEW_H rows of AGENDA_VIEW_W, 255 white */

bool agenda_view_begin(void)
{
    if (!scale.begin(AGENDA_VIEW_W, AGENDA_VIEW_H)) return false;
    if (!grey) grey = (uint8_t *)malloc(AGENDA_VIEW_W * AGENDA_VIEW_H);
    if (!grey) return false;
    memset(grey, 255, AGENDA_VIEW_W * AGENDA_VIEW_H);   /* the bands stay white */
    return true;
}

/* Held upright with the panel's top edge to the left, point (x, y) of
 * the upright picture is panel pixel (y, PANEL_H - 1 - x), in the panel's
 * own frame: a column of the picture is a row of the panel. On the Paper
 * Mono that frame is the computers' upright one turned round
 * (EINK_UPSIDE_DOWN); the canvas is in the panel's own frame either way. */
void agenda_view_draw(const uint8_t *agenda, uint8_t *panel, int threshold)
{
    if (!grey) return;
    scale.to_panel(agenda, grey, AGENDA_VIEW_W);
    const int stride = CANVAS_W / 8;
    for (int x = 0; x < AGENDA_VIEW_W; x++) {
        uint8_t *row = panel + (CANVAS_H - 1 - x) * stride;
        memset(row, 0xFF, stride);
        for (int y = 0; y < AGENDA_VIEW_H; y++) {
            if (grey[y * AGENDA_VIEW_W + x] >= threshold) continue;
            row[y >> 3] &= (uint8_t)~(0x80 >> (y & 7));
        }
    }
}

/* main.cpp's taps are in the computers' upright frame: back to the
 * panel's own, then the inverse of the above. */
bool agenda_view_touch(int x, int y, int *ax, int *ay)
{
#if EINK_UPSIDE_DOWN
    x = CANVAS_W - 1 - x;
    y = CANVAS_H - 1 - y;
#endif
    return scale.to_canvas(CANVAS_H - 1 - y, x, ax, ay);
}

#endif
