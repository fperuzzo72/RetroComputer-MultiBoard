#ifndef RETRO_BOARD_H
#define RETRO_BOARD_H
/* The Android board, platform-free part (retro_board.c): starts the chosen
 * machine on its own thread, keeps its picture, turns key events into the
 * HID reports the machines take, and runs the selector. The platform side
 * (android_jni.cpp on the device, tools/androidhost on the Mac) presents
 * the picture and supplies the menu. */
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Where NVS keeps its files. Before retro_board_start(). */
void retro_board_set_storage(const char *dir);
/* Bring up the machine chosen last time, on its own thread (8MB stack). */
void retro_board_start(void);

/* The picture as it is now: copies it into out (w*h RGB565, row-major),
 * returns its sequence number, which changes only when the picture does. */
uint32_t retro_board_picture(uint16_t *out, int *w, int *h, uint16_t *border);

/* A key, as a HID usage (0x04 'a' ... 0xE0-0xE7 modifiers), down or up. */
void retro_board_key(uint8_t usage, int down);

/* A finger on the panel, for a machine with a pointer (the Mac): where it
 * is in the machine's own pixels, and how many panel pixels make one of
 * them. Becomes the e-ink boards' trackpad (trackpad.c). */
int  retro_board_has_pointer(void);
void retro_board_touch(int touching, int mx, int my, float scale, unsigned long now_ms);
/* A second finger down beside the first, or lifted: the right button. */
void retro_board_touch_second(int down);

/* A mouse: how far it moved, in the machine's pixels, and its buttons
 * (bit 0 left, bit 1 right). For a board with a real one (Linux). */
void retro_board_mouse(int dx, int dy, int buttons);

/* Whether the running machine's picture is shown at 4:3 whatever its size
 * (display_set_four3), rather than with square pixels. */
int  retro_board_four3(void);
/* Whether it fills the panel at any scale, not only a whole one
 * (display_set_fit): the Agenda's 540x960 on the HiBreak's 824x1648. */
int  retro_board_fit(void);
/* Whether it wants the device held upright (the Agenda); the others are
 * shown in landscape. */
int  retro_board_portrait(void);

/* A machine that takes the panel as taps where the finger is (the Agenda),
 * neither a trackpad nor "a tap opens the selector": it sets this, and
 * retro_board_touch() hands it every finger down and up, in its own
 * pixels. */
extern void (*retro_board_tap_hook)(int down, int x, int y);
int  retro_board_has_taps(void);

/* HTTPS for a machine that goes online (the Agenda's Sincronizar), done by
 * the platform (android_jni.cpp: a TLS socket in Kotlin, with the system's
 * certificates and network). Returns the status, or < 0 with no answer;
 * *resp is malloc'ed (the caller frees it). NULL where there is none. */
extern int (*retro_board_http)(const char *method, const char *url, const char *depth, const char *type,
                               const char *user, const char *password, const char *body, size_t body_len,
                               char **resp, size_t *resp_len);

/* The selector: the platform is asked to show its menu by this hook... */
extern void (*retro_board_menu_hook)(void);
/* ...and answers with an entry of the running machine, or -1 to go back. */
void retro_board_menu_done(int entry);
/* Another computer: remembered, then the app starts over as it. */
void retro_board_choose_machine(int machine, int entry);
/* How the platform starts over (Android relaunches the Activity). */
extern void (*retro_board_restart_hook)(void);

#ifdef __cplusplus
}
#endif
#endif
