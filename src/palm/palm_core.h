/* palm_core.h - a Palm V (Palm OS 3.3) on CloudpilotEmu, as plain C.
 *
 * The wall between the core and everything else, like mac_core.h for the
 * Mac: palm_core.cpp is built with the core's flags (on the ESP32-S3 with
 * int32_t redefined to int, see palm_int.h) and nothing else includes the
 * core's headers. No board here: tools/palmhost builds this same file on
 * the Mac.
 *
 * Coordinates are the Palm's digitizer: x 0..159, y 0..219, where y 160 and
 * below is the silkscreen (the Graffiti area and its four buttons). The
 * core reads strokes there itself, so Graffiti needs nothing from us but
 * pen samples, often enough.
 */
#ifndef PALM_CORE_H
#define PALM_CORE_H
#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

#define PALM_LCD_W 160
#define PALM_LCD_H 160
#define PALM_DIGI_H 220

/* A buffer for the ROM image, to be filled and handed to palm_boot(), which
 * takes it over (and frees it once the ROM bank has its own copy). */
unsigned char *palm_rom_alloc(unsigned long size);

/* Which Palm (CloudpilotEmu's device id): "PalmV" unless set before boot. */
void palm_set_device(const char *id);

/* The hardware buttons' own icons, as the Buttons preferences panel draws
 * them (its Tbmp 1000..1004): Date Book, Address, To Do, Memo Pad, Calc.
 * Read from the ROM image before palm_boot; 1 = black. Returns how many
 * were found; a missing one is left with w = 0. */
typedef struct { int w, h; uint8_t px[32 * 32]; } PalmIcon;
int palm_rom_icons(const unsigned char *rom, unsigned long size, PalmIcon out[5]);

/* Pen samples handed over that the Palm has not taken yet. */
int palm_pen_pending(void);

/* 1 if the ROM is a Palm V one and the session came up. */
int palm_boot(unsigned char *rom, unsigned long size);

/* Run up to `cycles` CPU clocks. Returns how many emulated clocks passed:
 * more than asked when the Palm is idle, since the core skips the time it
 * would spend asleep. */
unsigned long palm_run(unsigned long cycles);
unsigned long palm_clocks_per_second(void);

int palm_ui_ready(void);     /* the OS has its UI up */
int palm_power_on(void);     /* not asleep */
unsigned long palm_os_version(void);

/* Pen in digitizer coordinates. down 0 = lifted. */
void palm_pen(int down, int x, int y);

/* Hardware buttons. */
enum { PALM_BTN_APP1, PALM_BTN_APP2, PALM_BTN_APP3, PALM_BTN_APP4,
       PALM_BTN_UP, PALM_BTN_DOWN, PALM_BTN_POWER };
void palm_button(int button, int down);

/* A character, as if typed (Palm's own encoding, Latin-1 above 0x7F). */
void palm_key(unsigned ch);

/* The LCD as 160x160 levels, 0 white .. 3 black (the Palm V's four greys,
 * which are the Paper Mono's four). Only rows *first..*last are written.
 * Returns 0 when nothing changed since the last call; full forces every
 * row. */
int palm_frame(uint8_t *levels, int full, int *first, int *last);

/* Bits per pixel the OS is drawing in (1 or 2 on a Palm V). */
int palm_frame_bpp(void);

/* Install a .prc/.pdb image (the core copies it). 1 done, 2 done but
 * the Palm wants a reset, <= 0 failed (DbInstaller::Result). */
int palm_install(const unsigned char *db, unsigned long size);

/* Session state for saving: the Palm's RAM in place, and the CPU and
 * peripherals as the core's savestate. */
unsigned char *palm_memory(unsigned long *size);
const unsigned char *palm_savestate(unsigned long *size);
int palm_restore(unsigned char *savestate, unsigned long size);

#ifdef __cplusplus
}
#endif
#endif
