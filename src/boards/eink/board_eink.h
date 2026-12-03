#ifndef BOARD_EINK_H
#define BOARD_EINK_H
#ifdef __cplusplus
extern "C" {
#endif

/* What main.cpp's input task offers the menus.
 *
 * While a menu is up (board_ui(1)), a tap on the panel is queued for it
 * instead of going to the machine; board_take_tap() waits for one. Taps
 * are in the upright frame (canvas.h). */

void board_ui(int on);

/* Mount the card and list the Mac's disc images on it (media_sd.cpp).
 * Once, at boot, before anything else uses the I2C bus the Paper Mono's
 * card supply is switched on. */
void media_begin(void);

/* 1 and the tap in x,y, or 0 if none came within `wait_ms`. */
int  board_take_tap(int *x, int *y, unsigned long wait_ms);

/* The power button (EINK_POWER_BUTTON): clicked once, the board is to
 * switch off. A machine that wants a last picture (the Agenda writes
 * DESLIGADO in its bottom bar) polls board_power_off_pending(), draws it,
 * and calls board_power_off(). Nobody answering within 2s, the board puts
 * up its own "Desligado" and switches off anyway.
 *
 * board_power_off(): a full refresh of the canvas as it stands, which
 * leaves the panel clean, then the power cut. Never returns. */
int  board_power_off_pending(void);
void board_power_off(void);

/* The card, one writer at a time. SdFat is not safe from two tasks: the
 * console's `put` (board task) and the Palm saving its session (machine
 * task) at once left the PaperS3's card answering nothing until it was
 * taken out (2026-12-03). Recursive; held for a whole operation. */
void board_sd_lock(void);
void board_sd_unlock(void);

#ifdef __cplusplus
}
#endif
#endif
