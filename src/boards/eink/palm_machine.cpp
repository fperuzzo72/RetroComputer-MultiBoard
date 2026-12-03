/* palm_machine.cpp - a Palm V with Palm OS 3.3 on the e-ink boards.
 *
 * The Palm itself is src/palm/palm_core.cpp over CloudpilotEmu, built in an
 * environment of its own (tools/palm_core.py); this side has the board:
 * the card, the panel, the pen.
 *
 * Held upright with the buttons on the LEFT, as the Agenda is held
 * (agenda_view.cpp): a portrait picture of CANVAS_H x CANVAS_W, 480x800 on
 * the Paper Mono, which is
 *
 *   y   0..479   the LCD, 160x160 at 3x
 *   y 480..659   the silkscreen at 3x (Graffiti and its four buttons);
 *                the pen goes to the Palm's digitizer there as it is, so
 *                Graffiti is the Palm's own
 *   y 660..799   the hardware buttons: Date Book, Address, the scroll
 *                rocker, To Do, Memo
 *
 * The pen is every touch sample (Machine.pen, main.cpp's input task, every
 * 10ms): in the old PaperS3 port Graffiti failed because touch was read
 * once a panel refresh.
 *
 * The ROM is the owner's, on the card: /palm/Palm-V-3.3-en.rom. Never in
 * the firmware or the repository. The session (RAM and the CPU's state) is
 * /palm/sessao.bin, written on `palm salva` and when the power button
 * switches the board off, read at boot.
 *
 * FIRST VERSION, for measuring: one bit (levels 2 and 3 black). Four greys
 * by the panel's overlay mode come next.
 */
#if HAVE_MACHINE_PALM

#include <Arduino.h>
#include <SDCardManager.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "machine.h"
#include "board_eink.h"
#include "canvas.h"
#include "panel_eink.h"
#include "eink_board.h"
#include "palm_core.h"
#include <string>
#include <time.h>
#if HAVE_MACHINE_AGENDA
#include "palm_datebook.h"
#endif
#ifdef PALM_PROFILE
extern "C" void palm_profile(char *out, int n);
#endif
#include "palm_font5x7.h"
#include "silkscreen_gray.h"

/* malloc from this many bytes up goes to PSRAM (see p_run) */
#ifndef PALM_EXTMEM_FROM
#define PALM_EXTMEM_FROM 16
#endif

#define ROM_PATH     "/palm/Palm-V-3.3-en.rom"
#define SESSION_PATH "/palm/sessao.bin"
#define SESSION_TMP  "/palm/sessao.tmp"

/* The portrait picture: the panel held upright, PW x PH (480x800 on the
 * Paper Mono, 540x960 on the PaperS3). The Palm fills its width: one Palm
 * pixel is PW/160 panel pixels, 3 on the Paper Mono and 3.375 on the
 * PaperS3 (nearest pixel, so columns of 3 and 4 there). The LCD, the
 * silkscreen below it, and the button bar in what is left. */
#define PW CANVAS_H
#define PH CANVAS_W
#define PS(v) ((v) * PW / PALM_LCD_W)               /* Palm pixels to panel pixels */
#define LCD_Y 0
#define SILK_Y PS(PALM_LCD_H)                       /* 480; 540 */
#define BAR_Y PS(PALM_LCD_H + 60)                   /* 660; 742 */

static volatile bool is_ready;
static unsigned long draws;
static QueueHandle_t pen_queue;
typedef struct { int16_t x, y; int8_t down; } PenSample;

static uint8_t *lcd;   /* PALM_LCD_W x PALM_LCD_H levels, in PSRAM: internal RAM is short */
static uint8_t *shown; /* what the panel was last given, the same way */

/* The text caret blinking is two LCD columns 11 tall going black and white
 * twice a second; on this panel every change is a whole refresh, so the
 * screen flashed with it (the owner, 2026-12-03). A change that is only
 * that is not drawn, as the Mac's panel.cpp does with TeachText's caret;
 * a typed letter is wider and goes out at once, caret and all. */
static bool caret_only(int first, int last)
{
    int c0 = PALM_LCD_W, c1 = -1, n = 0, y0 = -1, y1 = -1;
    for (int y = first; y <= last; y++)
        for (int x = 0; x < PALM_LCD_W; x++) {
            const int i = y * PALM_LCD_W + x;
            if (lcd[i] == shown[i]) continue;
            if (x < c0) c0 = x;
            if (x > c1) c1 = x;
            if (y0 < 0) y0 = y;
            y1 = y;
            if (++n > 32 || c1 - c0 > 1) return false;
        }
    return n > 0 && y1 - y0 < 16;   /* 2 columns, 11 rows in Memo Pad (palmhost) */
}

/* --- drawing, in the portrait frame ------------------------------------ */

/* Portrait (x, y) is panel pixel (y, CANVAS_H - 1 - x) in the panel's own
 * frame: the same turn as agenda_view_draw, buttons to the left. */
static inline void px(uint8_t *c, int x, int y, int black)
{
    if ((unsigned)x >= PW || (unsigned)y >= PH) return;
    uint8_t *b = c + (CANVAS_H - 1 - x) * (CANVAS_W / 8) + (y >> 3);
    const uint8_t m = (uint8_t)(0x80 >> (y & 7));
    if (black) *b &= (uint8_t)~m;
    else *b |= m;
}

static void fill(uint8_t *c, int x, int y, int w, int h, int black)
{
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++) px(c, i, j, black);
}

static void frame_rect(uint8_t *c, int x, int y, int w, int h, int t)
{
    fill(c, x, y, w, t, 1);
    fill(c, x, y + h - t, w, t, 1);
    fill(c, x, y, t, h, 1);
    fill(c, x + w - t, y, t, h, 1);
}

static void text(uint8_t *c, const char *s, int x, int y, int scale)
{
    for (; *s; s++, x += 6 * scale) {
        const uint8_t *g = glyph5x7(*s);
        for (int r = 0; r < 7; r++)
            for (int k = 0; k < 5; k++)
                if (g[r] & (0x10 >> k)) fill(c, x + k * scale, y + r * scale, scale, scale, 1);
    }
}

/* The hardware buttons along the bottom of the portrait picture, drawn
 * with the Palm's own icons (palm_rom_icons: the Buttons panel's) and the
 * rocker as two arrows. The labels stay for the console and for a ROM
 * without the icons. */
static const struct { const char *label; int button; int icon; } kButtons[] = {
    {"DATE", PALM_BTN_APP1, 0}, {"ADDR", PALM_BTN_APP2, 1}, {"UP", PALM_BTN_UP, -1},
    {"DOWN", PALM_BTN_DOWN, -1}, {"TODO", PALM_BTN_APP3, 2}, {"MEMO", PALM_BTN_APP4, 3},
};
#define NBUTTONS 6
#define BTN_W (PW / NBUTTONS)
static PalmIcon *icons;   /* 5, in PSRAM */

static void arrow(uint8_t *c, int cx, int cy, int up)
{
    const int h = 30;   /* a triangle 60 wide, 30 tall */
    for (int r = 0; r < h; r++) {
        const int half = up ? r : h - 1 - r;
        fill(c, cx - half, cy - h / 2 + r, 2 * half + 1, 1, 1);
    }
}

static void draw_static(uint8_t *c)
{
    memset(c, 0xFF, CANVAS_BYTES);   /* the whole panel white */
    for (int y = SILK_Y; y < BAR_Y; y++) {
        const int sy = (y - SILK_Y) * SILK_H / (BAR_Y - SILK_Y);
        for (int x = 0; x < PW; x++)
            if (SILK_GRAY[sy * SILK_W + x * SILK_W / PW] < 128) px(c, x, y, 1);
    }
    for (int i = 0; i < NBUTTONS; i++) {
        const int x = i * BTN_W, cx = x + BTN_W / 2, cy = BAR_Y + (PH - BAR_Y) / 2;
        const int ic = kButtons[i].icon;
        /* a frame for the rocker only: the icons are their own buttons
         * (the owner's choice, 2026-12-03) */
        if (ic < 0 || !icons || !icons[ic].w) frame_rect(c, x + 6, BAR_Y + 20, BTN_W - 12, PH - BAR_Y - 40, 3);
        if (ic < 0) {
            arrow(c, cx, cy, kButtons[i].button == PALM_BTN_UP);
        } else if (icons && icons[ic].w) {
            const PalmIcon &k = icons[ic];
            const int ox = cx - PS(k.w) / 2, oy = cy - PS(k.h) / 2;
            for (int y = 0; y < k.h; y++)
                for (int xx = 0; xx < k.w; xx++)
                    if (k.px[y * k.w + xx])
                        fill(c, ox + PS(xx), oy + PS(y), PS(xx + 1) - PS(xx), PS(y + 1) - PS(y), 1);
        } else {
            const int tw = (int)strlen(kButtons[i].label) * 12 - 2;
            text(c, kButtons[i].label, cx - tw / 2, cy - 7, 2);
        }
    }
}

/* The Palm's four greys on a 1-bit panel: an ordered 2x2 dither, fixed
 * to the panel's pixels. Light grey is one black pixel in four, dark grey
 * three, close to the Palm's own 1/3 and 2/3. A Palm pixel is at least 3x3
 * panel pixels, so the pattern reads as a grey and not as noise; black and
 * white, all the OS draws, come out as before. */
static inline int dither_black(int level, int x, int y)
{
    if (level <= 0) return 0;
    if (level >= 3) return 1;
    const int corner = (x & 1) && (y & 1);     /* 1 of the 4 */
    return level == 1 ? corner : !corner;
}

static void draw_lcd_rows(uint8_t *c, int first, int last)
{
    for (int y = first; y <= last; y++)
        for (int x = 0; x < PALM_LCD_W; x++) {
            const int level = lcd[y * PALM_LCD_W + x];
            const int x0 = PS(x), x1 = PS(x + 1), y0 = LCD_Y + PS(y), y1 = LCD_Y + PS(y + 1);
            if (level == 0 || level >= 3) {
                fill(c, x0, y0, x1 - x0, y1 - y0, level >= 3);
                continue;
            }
            for (int j = y0; j < y1; j++)
                for (int i = x0; i < x1; i++) px(c, i, j, dither_black(level, i, j));
        }
}

/* --- the pen ------------------------------------------------------------ */

static void p_pen(int x, int y, int down)
{
    if (!pen_queue) return;
    PenSample s = {(int16_t)x, (int16_t)y, (int8_t)down};
    xQueueSend(pen_queue, &s, 0);
}

/* main.cpp's upright frame back to the panel's own, then to portrait: the
 * inverse of px(), as agenda_view_touch. */
static void to_portrait(int x, int y, int *ax, int *ay)
{
#if EINK_UPSIDE_DOWN
    x = CANVAS_W - 1 - x;
    y = CANVAS_H - 1 - y;
#endif
    *ax = CANVAS_H - 1 - y;
    *ay = x;
}

static int pen_on_palm, button_down = -1, swallow;
/* The session is saved 30s after the last touch that did something: the
 * PaperS3 has no power button the firmware sees, and a reset (a flash, a
 * cable) used to lose everything since the last `palm salva`. */
static uint32_t touched_ms;
/* A fixed workload to time: from a hardware button to the picture
 * standing still for a second (Date Book opening, say). */
static uint64_t settle_from_us, settle_last_us;
static const char *settle_what;

/* Per stroke, on the console: how many samples, how long the finger was
 * down, and how long after it came up the Palm took the last of them. */
static uint64_t stroke_t0, stroke_up, stroke_up_ms, stroke_t0_ms;
static uint32_t letter_wait_ms;   /* millis() at pen-up, until the LCD changes */
static int stroke_n, stroke_pending_up;

/* The touch panel gives a position every ~11ms, and the Palm OS takes one
 * every ~7ms of its own time, which at 17% of a Palm V is ~40ms of ours:
 * handed every sample, a half-second stroke left 39 queued and took 2.3s
 * more to come in (measured on the device, 2026-12-02). So only the latest
 * position waits here, and goes over when the Palm has taken the one
 * before: it samples the finger as fast as it can, as a real one does.
 * Graffiti reads the strokes the same (palmhost, PALM_COALESCE). */
static int latest_x, latest_y, have_latest;

static void pen_hand_over(void)
{
    if (have_latest && palm_pen_pending() == 0) {
        palm_pen(1, latest_x, latest_y);
        have_latest = 0;
    }
}

static void pen_sample(const PenSample &s)
{
    if (!s.down) {
        if (pen_on_palm || button_down >= 0) touched_ms = millis() | 1;
        if (pen_on_palm) {
            if (have_latest) palm_pen(1, latest_x, latest_y);
            have_latest = 0;
            palm_pen(0, 0, 0);
            stroke_up = esp_timer_get_time();
            stroke_up_ms = millis();
            letter_wait_ms = millis() | 1;
            stroke_pending_up = palm_pen_pending();
        }
        if (button_down >= 0) palm_button(kButtons[button_down].button, 0);
        pen_on_palm = 0;
        button_down = -1;
        swallow = 0;
        return;
    }
    int ax, ay;
    to_portrait(s.x, s.y, &ax, &ay);
    if (button_down >= 0 || swallow) return;   /* a button holds the pen until it lifts */
    if (ay >= BAR_Y && !pen_on_palm) {
        const int i = ax < 0 ? -1 : ax / BTN_W;
        if (i >= 0 && i < NBUTTONS) {
            button_down = i;
            palm_button(kButtons[i].button, 1);
            settle_from_us = settle_last_us = esp_timer_get_time();
            settle_what = kButtons[i].label;
        }
        return;
    }
    if (!palm_power_on() && !pen_on_palm) {
        /* asleep: the pen does nothing on a real one either; any button
         * wakes it, and so does touching here */
        palm_button(PALM_BTN_POWER, 1);
        palm_button(PALM_BTN_POWER, 0);
        swallow = 1;   /* this touch only woke it */
        return;
    }
    int dx = ax * PALM_LCD_W / PW, dy = ay * PALM_LCD_W / PW;
    if (dx < 0) dx = 0;
    if (dx > PALM_LCD_W - 1) dx = PALM_LCD_W - 1;
    if (dy < 0) dy = 0;
    if (dy > PALM_DIGI_H - 1) dy = PALM_DIGI_H - 1;
    if (!pen_on_palm) {
        stroke_t0 = esp_timer_get_time();
        stroke_t0_ms = millis();
        stroke_n = 0;
        palm_pen(1, dx, dy);   /* the pen-down at once */
    } else {
        latest_x = dx; latest_y = dy; have_latest = 1;
    }
    stroke_n++;
    pen_on_palm = 1;
}

/* --- the card ----------------------------------------------------------- */

static bool load_rom_locked(unsigned char **rom, unsigned long *size)
{
    FsFile f = SDCardManager::getInstance().open(ROM_PATH);
    if (!f) { Serial.println("palm: no " ROM_PATH " on the card"); return false; }
    *size = f.fileSize();
    *rom = palm_rom_alloc(*size);
    if (!*rom) { Serial.printf("palm: no memory for the ROM (%lu bytes)\n", *size); return false; }
    const bool ok = f.read(*rom, *size) == (int)*size;
    f.close();
    Serial.printf("palm: ROM %lu bytes %s\n", *size, ok ? "read" : "READ FAILED");
    return ok;
}

static bool load_rom(unsigned char **rom, unsigned long *size)
{
    board_sd_lock();
    const bool r = load_rom_locked(rom, size);
    board_sd_unlock();
    return r;
}

static bool save_session_locked(void)
{
    const uint32_t t0 = millis();
    unsigned long ms, ss;
    unsigned char *m = palm_memory(&ms);
    const unsigned char *s = palm_savestate(&ss);
    if (!s) { Serial.println("palm: no savestate"); return false; }
    SDCardManager &sd = SDCardManager::getInstance();
    sd.mkdir("/palm", true);
    FsFile f = sd.open(SESSION_TMP, O_WRONLY | O_CREAT | O_TRUNC);
    if (!f) { Serial.println("palm: cannot write " SESSION_TMP); return false; }
    uint32_t head[3] = {0x50414C4D /* PALM */, (uint32_t)ms, (uint32_t)ss};
    bool ok = f.write((const uint8_t *)head, sizeof head) == sizeof head &&
              f.write(m, ms) == ms && f.write(s, ss) == ss;
    ok = f.close() && ok;
    if (ok) {
        if (sd.exists(SESSION_PATH)) sd.remove(SESSION_PATH);
        ok = sd.rename(SESSION_TMP, SESSION_PATH);
    }
    Serial.printf("palm: session %s, %lu + %lu bytes, %lu ms\n", ok ? "saved" : "SAVE FAILED", ms, ss,
                  (unsigned long)(millis() - t0));
    return ok;
}

static bool save_session(void)
{
    board_sd_lock();
    const bool r = save_session_locked();
    board_sd_unlock();
    return r;
}

/* Apps from the card: every .prc and .pdb in /palm/instalar goes into the
 * Palm once its UI is up (and on `palm instala`), then moves to
 * /palm/instalados and the session is saved. The launcher does not rescan
 * while it is open, so Memo Pad is opened after an install: the home
 * button then shows the new icons. */
#define INSTALL_DIR "/palm/instalar"
#define INSTALLED_DIR "/palm/instalados"
static uint32_t install_release_ms;

static int install_from_card_locked(void)
{
    SDCardManager &sd = SDCardManager::getInstance();
    FsFile dir = sd.open(INSTALL_DIR);
    if (!dir || !dir.isDirectory()) return 0;
    sd.mkdir(INSTALLED_DIR, true);
    char names[24][64];
    int n = 0;
    FsFile f;
    while (n < 24 && f.openNext(&dir, O_RDONLY)) {
        char name[64];
        f.getName(name, sizeof name);
        const size_t len = strlen(name);
        if (!f.isDirectory() && len > 4 && (!strcasecmp(name + len - 4, ".prc") || !strcasecmp(name + len - 4, ".pdb")))
            strcpy(names[n++], name);
        f.close();
    }
    dir.close();
    int done = 0;
    for (int i = 0; i < n; i++) {
        char from[96], to[96];
        snprintf(from, sizeof from, INSTALL_DIR "/%s", names[i]);
        snprintf(to, sizeof to, INSTALLED_DIR "/%s", names[i]);
        FsFile in = sd.open(from);
        const unsigned long size = in ? in.fileSize() : 0;
        unsigned char *buf = size ? (unsigned char *)heap_caps_malloc(size, MALLOC_CAP_SPIRAM) : nullptr;
        const bool read = buf && in.read(buf, size) == (int)size;
        in.close();
        const int res = read ? palm_install(buf, size) : 0;
        free(buf);
        Serial.printf("palm: install %s (%lu bytes): %s\n", names[i], size,
                      res == 1 ? "ok" : res == 2 ? "ok, the Palm wants a reset" : "FAILED");
        if (res >= 1) {
            done++;
            if (sd.exists(to)) sd.remove(to);
            sd.rename(from, to);
        }
    }
    if (done) {
        palm_button(PALM_BTN_APP4, 1);
        install_release_ms = millis() | 1;
    }
    return done;
}

static int install_from_card(void)
{
    board_sd_lock();
    const int r = install_from_card_locked();
    board_sd_unlock();
    return r;
}

static volatile bool want_save, want_stats, want_bench, want_install, want_datebook, force_datebook;

/* The Agenda as the Date Book, one way (palm_datebook.h): on entering the
 * Palm (and on `palm agenda`) the database is built from the Agenda's
 * files, and if it differs from the one that went in last time it
 * replaces the Palm's Date Book. The Date Book app is left first (Memo
 * Pad pressed, the install 1.5s later), because it holds its database
 * open. What went in is remembered by a hash in /palm/agenda-sinc.txt,
 * written once the session holding it is saved. */
#if HAVE_MACHINE_AGENDA
#define DATEBOOK_STATE "/palm/agenda-sinc.txt"
static std::string *datebook_pdb;          /* waiting to go in */
static uint32_t datebook_hash, datebook_hash_in;   /* built; installed and waiting for the session save */
static uint32_t datebook_release_ms, datebook_install_ms;

static void datebook_check(bool force)
{
    if (datebook_pdb) return;
    const uint32_t t0 = millis();
    board_sd_lock();
    uint32_t last = 0;
    FsFile f = SDCardManager::getInstance().open(DATEBOOK_STATE);
    if (f) {
        char buf[16] = {};
        f.read((uint8_t *)buf, sizeof buf - 1);
        f.close();
        last = strtoul(buf, nullptr, 16);
    }
    DatebookCounts c;
    std::string *pdb = new std::string(palm_datebook_build(agenda_card_storage(), (uint32_t)(time(nullptr) + 2082844800u), &c));
    board_sd_unlock();
    datebook_hash = palm_datebook_hash(*pdb);
    Serial.printf("palm: agenda: %d own, %d series, %d iCloud (%d hidden as own), %d birthdays, %d out of the Palm's years; "
                  "%u bytes, hash %08lx, last in %08lx, %lu ms\n", c.own, c.series, c.cloud, c.hidden, c.birthdays, c.skipped,
                  (unsigned)pdb->size(), (unsigned long)datebook_hash, (unsigned long)last, (unsigned long)(millis() - t0));
    if (datebook_hash == last && !force) {
        Serial.println("palm: agenda: the Date Book is up to date");
        delete pdb;
        return;
    }
    datebook_pdb = pdb;
    palm_button(PALM_BTN_APP4, 1);   /* out of the Date Book */
    datebook_release_ms = millis() | 1;
    datebook_install_ms = (millis() + 1500) | 1;
}

static void datebook_service(void)
{
    if (datebook_release_ms && millis() - datebook_release_ms > 300) {
        palm_button(PALM_BTN_APP4, 0);
        datebook_release_ms = 0;
    }
    if (datebook_install_ms && !datebook_release_ms && (int32_t)(millis() - datebook_install_ms) >= 0) {
        datebook_install_ms = 0;
        const int res = palm_install((const unsigned char *)datebook_pdb->data(), datebook_pdb->size());
        Serial.printf("palm: agenda: Date Book install: %s\n", res == 1 ? "ok" : res == 2 ? "ok, the Palm wants a reset" : "FAILED");
        delete datebook_pdb;
        datebook_pdb = nullptr;
        if (res >= 1) {
            datebook_hash_in = datebook_hash;
            want_save = true;
        }
    }
}

static bool datebook_busy(void) { return datebook_pdb != nullptr; }

/* After a session save: the Date Book in it is the one remembered. */
static void datebook_saved(void)
{
    if (!datebook_hash_in) return;
    board_sd_lock();
    FsFile f = SDCardManager::getInstance().open(DATEBOOK_STATE, O_WRONLY | O_CREAT | O_TRUNC);
    if (f) {
        char buf[16];
        const int n = snprintf(buf, sizeof buf, "%08lx\n", (unsigned long)datebook_hash_in);
        f.write((const uint8_t *)buf, n);
        f.close();
    }
    board_sd_unlock();
    datebook_hash_in = 0;
}
#else
static void datebook_check(bool) {}
static void datebook_service(void) {}
static bool datebook_busy(void) { return false; }
static void datebook_saved(void) {}
#endif

static bool restore_session_locked(void)
{
    FsFile f = SDCardManager::getInstance().open(SESSION_PATH);
    if (!f) return false;
    uint32_t head[3];
    unsigned long mine;
    unsigned char *m = palm_memory(&mine);
    bool ok = f.read((uint8_t *)head, sizeof head) == sizeof head && head[0] == 0x50414C4D && head[1] == mine;
    unsigned char *s = ok ? (unsigned char *)heap_caps_malloc(head[2], MALLOC_CAP_SPIRAM) : nullptr;
    ok = ok && s && f.read(m, mine) == (int)mine && f.read(s, head[2]) == (int)head[2];
    f.close();
    ok = ok && palm_restore(s, head[2]);
    free(s);
    Serial.printf("palm: session %s\n", ok ? "restored" : "NOT restored (a fresh Palm)");
    return ok;
}

static bool restore_session(void)
{
    board_sd_lock();
    const bool r = restore_session_locked();
    board_sd_unlock();
    return r;
}

/* --- measuring ------------------------------------------------------------ */

static uint64_t stat_emu, stat_busy_us, stat_t0, stat_cpu_us, stat_cpu_emu;   /* stat_emu: emulated microseconds */
static uint64_t boot_us, boot_ui_us;
static double boot_ui_emu;
/* `palm bench`: a fixed workload to time the CPU by. The hardware buttons
 * in turn (Date Book, Address, To Do, Memo, Date Book), 3s apart, and the
 * speed of the instructions run meanwhile: opening an app is drawing and
 * database work, what the owner waits for. */
static const int kBenchButtons[] = {PALM_BTN_APP1, PALM_BTN_APP2, PALM_BTN_APP3, PALM_BTN_APP4, PALM_BTN_APP1};
#define BENCH_STEPS 5
static int bench_step = -1;
static uint32_t bench_next_ms;
static uint64_t bench_cpu_us, bench_cpu_emu, bench_t0;

static void bench_service(void)
{
    if (want_bench) {
        want_bench = false;
        bench_step = 0;
        bench_next_ms = millis();
        bench_cpu_us = bench_cpu_emu = 0;
        bench_t0 = esp_timer_get_time();
#ifdef PALM_PROFILE
        char prof[200];
        palm_profile(prof, sizeof prof);   /* start the profile afresh */
#endif
    }
    if (bench_step < 0 || (int32_t)(millis() - bench_next_ms) < 0) return;
    if (bench_step < 2 * BENCH_STEPS) {
        const int b = kBenchButtons[bench_step / 2];
        palm_button(b, (bench_step & 1) == 0);
        bench_next_ms = millis() + ((bench_step & 1) ? 3000 : 200);
        bench_step++;
        return;
    }
    Serial.printf("palm: bench: %.3fs of Palm instructions in %.3fs: %.1f%% of a Palm V (%.1fs wall)\n",
                  bench_cpu_emu / 1e6, bench_cpu_us / 1e6, bench_cpu_us ? 100.0 * bench_cpu_emu / bench_cpu_us : 0,
                  (esp_timer_get_time() - bench_t0) / 1e6);
#ifdef PALM_PROFILE
    char prof[200];
    palm_profile(prof, sizeof prof);
    Serial.printf("palm: bench: %s\n", prof);
#endif
    bench_step = -1;
}
static uint64_t total_emu;   /* emulated microseconds */

static void stats_line(void)
{
    const uint64_t now = esp_timer_get_time();
    const double wall = (now - stat_t0) / 1e6;
    const double emu = stat_emu / 1e6;
    const double busy = stat_busy_us / 1e6;
    const double cpu = stat_cpu_us / 1e6, cpu_emu = stat_cpu_emu / 1e6;
    Serial.printf("palm: %.1fs wall: %.1fs emulated (%.0f%% of real time), emulating %.0f%% of the wall; "
                  "CPU %.0f%% of a Palm V (%.2fs of instructions in %.2fs); %lu pictures; internal %u PSRAM %u\n",
                  wall, emu, wall > 0 ? 100 * emu / wall : 0, wall > 0 ? 100 * busy / wall : 0,
                  cpu > 0 ? 100 * cpu_emu / cpu : 0, cpu_emu, cpu, draws,
                  heap_caps_get_free_size(MALLOC_CAP_INTERNAL), heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    stat_emu = stat_busy_us = stat_cpu_us = stat_cpu_emu = 0;
#ifdef PALM_PROFILE
    if (bench_step < 0) {   /* a bench keeps its own profile */
    char prof[200];
    palm_profile(prof, sizeof prof);
    Serial.printf("palm: %s\n", prof);
    }
#endif
    stat_t0 = now;
}

/* --- the machine ------------------------------------------------------------ */

static void halt(const char *why)
{
    Serial.printf("palm: %s\n", why);
    board_ui(1);
    panel_canvas_lock();
    uint8_t *c = panel_canvas();
    memset(c, 0xFF, CANVAS_BYTES);
    text(c, "PALM:", 20, 300, 3);
    text(c, why, 20, 340, 2);
    panel_canvas_unlock();
    panel_request_full();
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
}

static void p_run(void)
{
    pen_queue = xQueueCreate(64, sizeof(PenSample));
    /* The core makes thousands of small allocations, and under 4kB they go
     * to internal RAM: the first boot on the device ran it dry inside
     * Initialize and printf's lock could not be made (abort, 2026-12-02).
     * Everything from 16 bytes up into PSRAM, as the Agenda does; no BLE
     * or Wi-Fi here needs the internal RAM. */
    heap_caps_malloc_extmem_enable(PALM_EXTMEM_FROM);
    lcd = (uint8_t *)heap_caps_calloc(PALM_LCD_W * PALM_LCD_H, 1, MALLOC_CAP_SPIRAM);
    shown = (uint8_t *)heap_caps_calloc(PALM_LCD_W * PALM_LCD_H, 1, MALLOC_CAP_SPIRAM);
    unsigned char *rom;
    unsigned long size;
    Serial.printf("palm: before boot internal %u, PSRAM %u (largest %u)\n", heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  heap_caps_get_free_size(MALLOC_CAP_SPIRAM), heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    if (!load_rom(&rom, &size)) halt("NO ROM ON THE CARD");
    icons = (PalmIcon *)heap_caps_calloc(5, sizeof(PalmIcon), MALLOC_CAP_SPIRAM);
    if (icons) Serial.printf("palm: %d button icons from the ROM\n", palm_rom_icons(rom, size, icons));
    boot_us = esp_timer_get_time();
    if (!palm_boot(rom, size)) halt("NOT A PALM V ROM");
    const bool restored = restore_session();
    Serial.printf("palm: booted (malloc to PSRAM from %d bytes), %lu clocks/s, internal %u, PSRAM %u\n", PALM_EXTMEM_FROM, palm_clocks_per_second(),
                  heap_caps_get_free_size(MALLOC_CAP_INTERNAL), heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    board_ui(0);
    panel_canvas_lock();
    draw_static(panel_canvas());
    panel_canvas_unlock();
    panel_request_full();
    is_ready = true;

    uint64_t emu_us = esp_timer_get_time();
    stat_t0 = emu_us;
    uint32_t last_draw = 0, last_stats = 0;
    int full = 1;
    for (;;) {
        PenSample s;
        while (xQueueReceive(pen_queue, &s, 0) == pdTRUE) pen_sample(s);

        /* real time: run what the wall clock owes, in slices, and never
         * more than 20ms of the wall at once so the pen and the panel get
         * turns. At ~22% of a Palm V, the 50ms of Palm this used to run at
         * a go took ~230ms: the pen's samples piled up behind it and went
         * over in bursts that overflowed the core's queue (20), and
         * Graffiti read the strokes wrong (palmhost, PALM_BURST). */
        uint64_t now = esp_timer_get_time();
        if ((int64_t)(now - emu_us) > 500000) emu_us = now - 10000;   /* behind: do not catch up */
        if ((int64_t)(now - emu_us) > 0) {
            /* read every time: the ROM raises the PLL from 4 to ~16.6MHz
             * once it is running */
            const unsigned long cps = palm_clocks_per_second();
            uint64_t owe = (now - emu_us) * cps / 1000000;
            if (owe > cps / 20) owe = cps / 20;
            uint64_t done = 0;
            while (done < owe && esp_timer_get_time() - now < 20000) {
                /* new pen samples go over between slices, as they come */
                while (xQueueReceive(pen_queue, &s, 0) == pdTRUE) pen_sample(s);
                pen_hand_over();
                const unsigned long ask = owe - done > 20000 ? 20000 : (unsigned long)(owe - done);
                const uint64_t t0 = esp_timer_get_time();
                const unsigned long ran = palm_run(ask);
                /* a slice that came back with no more than it asked for
                 * was all instructions, no idle skipped: the CPU's speed */
                if (ran <= ask + ask / 16) {
                    const uint64_t us = esp_timer_get_time() - t0, emu = (uint64_t)ran * 1000000 / cps;
                    stat_cpu_us += us;
                    stat_cpu_emu += emu;
                    if (bench_step >= 0) { bench_cpu_us += us; bench_cpu_emu += emu; }
                }
                done += ran;
            }
            const uint64_t after = esp_timer_get_time();
            stat_busy_us += after - now;
            const uint64_t done_us = done * 1000000 / cps;
            stat_emu += done_us;
            total_emu += done_us;
            emu_us += done_us;
        } else {
            vTaskDelay(1);
        }
        if (stroke_up && palm_pen_pending() == 0) {
            const uint64_t t = esp_timer_get_time();
            Serial.printf("palm: [%lu] stroke of %d touch samples, down at [%lu], %.2fs down; %d still queued at pen-up, taken %.2fs after it\n",
                          (unsigned long)stroke_up_ms, stroke_n, (unsigned long)stroke_t0_ms, (stroke_up - stroke_t0) / 1e6,
                          stroke_pending_up, (t - stroke_up) / 1e6);
            stroke_up = 0;
        }
        if (!boot_ui_us && palm_ui_ready()) {
            want_install = true;
            want_datebook = true;
            boot_ui_us = esp_timer_get_time();
            boot_ui_emu = total_emu / 1e6;
            Serial.printf("palm: UI up %s after %.2fs of wall, %.2fs emulated\n", restored ? "(restored)" : "",
                          (boot_ui_us - boot_us) / 1e6, boot_ui_emu);
        }

        const uint32_t ms = millis();
        if (ms - last_draw >= 40) {
            last_draw = ms;
            int a, b;
            if (palm_frame(lcd, full, &a, &b) && (full || !caret_only(a, b))) {
                memcpy(shown + a * PALM_LCD_W, lcd + a * PALM_LCD_W, (b - a + 1) * PALM_LCD_W);
                panel_canvas_lock();
                draw_lcd_rows(panel_canvas(), a, b);
                panel_canvas_unlock();
                draws++;
                full = 0;
                if (letter_wait_ms && b < PALM_LCD_H) {
                    Serial.printf("palm: [%lu] LCD rows %d-%d changed, %lums after pen-up\n", (unsigned long)millis(), a, b,
                                  (unsigned long)(millis() - letter_wait_ms));
                    letter_wait_ms = 0;
                }
                if (settle_from_us) settle_last_us = esp_timer_get_time();
            }
            if (settle_from_us && esp_timer_get_time() - settle_last_us > 1000000) {
                Serial.printf("palm: %s: the picture stood still %.2fs after the button\n", settle_what,
                              (settle_last_us - settle_from_us) / 1e6);
                settle_from_us = 0;
            }
        }
        if (ms - last_stats >= 10000 || want_stats) { want_stats = false; last_stats = ms; stats_line(); }
        if (want_install && boot_ui_us && palm_power_on()) {
            want_install = false;
            if (install_from_card()) want_save = true;
        }
        if (want_datebook && !want_install && !install_release_ms && boot_ui_us && palm_power_on()) {
            want_datebook = false;
            datebook_check(force_datebook);
            force_datebook = false;
        }
        datebook_service();
        if (install_release_ms && millis() - install_release_ms > 300) {
            palm_button(PALM_BTN_APP4, 0);
            install_release_ms = 0;
        }
        if (touched_ms && !pen_on_palm && button_down < 0 && millis() - touched_ms > 30000) {
            touched_ms = 0;
            want_save = true;
        }
        if (want_save && !install_release_ms && !datebook_busy()) {
            want_save = false;
            if (save_session()) datebook_saved();
        }
        bench_service();
        if (board_power_off_pending()) {
            save_session();
            board_power_off();
        }
    }
}

static int p_prealloc(void) { return 1; }
static int p_ready(void) { return is_ready; }
static unsigned long p_frames(void) { return draws; }
static int p_type(const char *text) { (void)text; return 0; }
static int p_typing(void) { return 0; }
static int p_screen_row(int row, uint8_t *out, int max) { (void)row; (void)out; (void)max; return 0; }
static const char *p_screen_mode(void) { return "palm"; }
static int p_char_pattern(int code, uint8_t *rows8) { (void)code; (void)rows8; return 0; }
static int p_peek(int addr) { (void)addr; return -1; }
static void p_set_sound(int on) { (void)on; }
static int p_sound_on(void) { return 0; }
static int p_entry_count(void) { return 1; }
static const char *p_entry_name(int i) { (void)i; return "Palm V"; }
static void p_select_entry(int i) { (void)i; }
static int p_selected_entry(void) { return 0; }
static void p_switch_to(int entry) { (void)entry; }

/*   palm bench    time the CPU on a fixed workload (bench_service)
 *   palm salva    the session to the card now
 *   palm instala  install /palm/instalar's .prc and .pdb now
 *   palm agenda   the Agenda into the Date Book now, changed or not
 *   s             speed over the last stretch */
static int p_debug_command(const char *line)
{
    if (!strcmp(line, "palm salva")) { want_save = true; return 1; }
    if (!strcmp(line, "s")) { want_stats = true; return 1; }
    if (!strcmp(line, "palm bench")) { want_bench = true; return 1; }
    if (!strcmp(line, "palm instala")) { want_install = true; return 1; }
    if (!strcmp(line, "palm agenda")) { force_datebook = true; want_datebook = true; return 1; }
    return 0;
}

static const char *p_debug_help(void) { return "palm salva | palm instala | palm agenda | palm bench | s"; }

extern "C" const Machine palm_machine = {
    "Palm V",
    1,
    p_prealloc, p_run, p_ready, p_frames,
    NULL /* no keyboard yet: BLE stays off, its internal RAM free */, p_type, p_typing,
    p_screen_row, p_screen_mode, p_char_pattern, p_peek, NULL,
    p_set_sound, p_sound_on,
    p_entry_count, p_entry_name, p_select_entry, p_selected_entry, p_switch_to,
    p_debug_command, p_debug_help,
    NULL,
    p_pen,
};

#endif
