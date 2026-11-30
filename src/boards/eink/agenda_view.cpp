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

/* Held upright, point (x, y) is (799 - y, x) in the computers' upright
 * frame, and that, with the panel turned round (EINK_UPSIDE_DOWN), is
 * panel pixel (y, 479 - x): a column of the upright picture is a row of
 * the panel. */
void agenda_view_draw(const uint8_t *agenda, uint8_t *panel, int threshold)
{
    if (!grey) return;
    scale.to_panel(agenda, grey, AGENDA_VIEW_W);
    const int stride = CANVAS_W / 8;
    for (int x = 0; x < AGENDA_VIEW_W; x++) {
#if EINK_UPSIDE_DOWN
        uint8_t *row = panel + (CANVAS_H - 1 - x) * stride;
#else
        uint8_t *row = panel + x * stride;
#endif
        memset(row, 0xFF, stride);
        for (int y = 0; y < AGENDA_VIEW_H; y++) {
            if (grey[y * AGENDA_VIEW_W + x] >= threshold) continue;
#if EINK_UPSIDE_DOWN
            const int px = y;
#else
            const int px = CANVAS_W - 1 - y;
#endif
            row[px >> 3] &= (uint8_t)~(0x80 >> (px & 7));
        }
    }
}

bool agenda_view_touch(int x, int y, int *ax, int *ay)
{
    return scale.to_canvas(y, CANVAS_W - 1 - x, ax, ay);
}

#endif
