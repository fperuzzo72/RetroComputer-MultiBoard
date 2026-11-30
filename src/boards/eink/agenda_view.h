/* agenda_view.h - the Agenda's picture on the Paper Mono, and touch back.
 *
 * The Agenda's screens draw an upright 540x960 picture, one bit a pixel
 * (Agenda-PaperS3's ui/canvas.h), and were drawn and approved for the
 * PaperS3. Here, as on the Kindle (Agenda-PaperS3's kindle/scale.cpp, used
 * as it is), they are scaled to the panel's height rather than laid out
 * again: 5/6, 450x800, with white bands of 15 pixels each side.
 *
 * The device is held upright for it, turned a quarter round anticlockwise
 * from the way the computers hold it (canvas.h: buttons along the top), so
 * the buttons end up on the left, as the owner holds the other apps.
 * (Buttons on the right was the first version, 2026-11-30.) The scaled picture comes out in greys and
 * the panel is one bit: a pixel goes black when its grey is under
 * `threshold` (0-255; the grey is the Kindle's, squared, so 128 means
 * about 30% of it was black in the PaperS3's picture).
 *
 * No hardware here, so tools/agenda_eink draws the same screens on the
 * development machine. */
#ifndef EINK_AGENDA_VIEW_H
#define EINK_AGENDA_VIEW_H

#include <stdint.h>

#define AGENDA_VIEW_W 480   /* held upright */
#define AGENDA_VIEW_H 800
#define AGENDA_THRESHOLD 128

/* Once, before anything else here. False if it cannot (no memory). */
bool agenda_view_begin(void);

/* The Agenda's picture into a panel canvas (canvas.h: the panel's own
 * frame, a set bit white), all of it. */
void agenda_view_draw(const uint8_t *agenda, uint8_t *panel, int threshold);

/* A tap in the upright frame of the computers (main.cpp's taps) into the
 * Agenda's own coordinates; false on the white bands. */
bool agenda_view_touch(int x, int y, int *ax, int *ay);

#endif
