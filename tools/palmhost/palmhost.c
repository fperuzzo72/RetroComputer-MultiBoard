/* palmhost - the Palm V on the development machine, through the same
 * src/palm/palm_core.cpp the boards use. See build.sh.
 *
 *   palmhost ROM "COMMANDS"
 *
 * Commands, separated by ';':
 *   run S            S emulated seconds
 *   tap X Y          pen down and up at digitizer X Y (y >= 160 is the silkscreen)
 *   stroke X Y X Y.. a pen stroke through those points, sampled every 10ms
 *                    emulated (Graffiti, in the silkscreen's left or right box)
 *   btn NAME         app1..app4, up, down, power: press and release
 *   key TEXT         type TEXT
 *   shot FILE        the panel's view as a PNG: the LCD and the silkscreen,
 *                    3x, in the four greys the Paper Mono can show
 *   install FILE     a .prc or .pdb into the Palm's RAM
 *   status           power, UI, OS version, bits per pixel
 *   save FILE        RAM + savestate to FILE      load FILE  the reverse
 *
 * Emulated time is all there is here: the Palm's idle is skipped by the
 * core, so a minute of Palm can take milliseconds. `perf` lines report how
 * much of the wall clock the busy part took, which is the number that
 * matters on the ESP32.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <zlib.h>

#include "palm_core.h"
#ifdef PALM_COUNT_OPS
#include <dlfcn.h>
uint64_t gPalmOpCount[65536];
extern void **cpufunctbl;
/* `ops FILE`: every opcode handler run since the start, by name, with its
 * count; tools/palm_hot_ops.py picks the boards' IRAM ones from it. */
static void dump_ops(const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); return; }
    for (int op = 0; op < 65536; op++) {
        if (!gPalmOpCount[op]) continue;
        Dl_info d;
        const char *name = dladdr(cpufunctbl[op], &d) && d.dli_sname ? d.dli_sname : "?";
        fprintf(f, "%s %llu\n", name, (unsigned long long)gPalmOpCount[op]);
    }
    fclose(f);
}
#endif
#include "silkscreen_gray.h"

static uint8_t lcd[PALM_LCD_W * PALM_LCD_H];
static double wall_busy;
static int changed;
/* PALM_COALESCE: as the board would, hold only the latest position and hand
 * it over when the Palm has taken the one before. */
static int coalesce, have_latest, lx, ly, handed;
int palm_pen_pending(void);
static double emu_seconds, busy_seconds, busy_cycles;   /* busy: slices with no idle skipped */

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

unsigned long palm_pc(void);
static int sampling;
static unsigned long pcs[4096][2];
static int npcs;
static void sample_pc(void) {
    unsigned long pc = palm_pc() & ~0xfUL;   /* 16-byte buckets */
    for (int i = 0; i < npcs; i++) if (pcs[i][0] == pc) { pcs[i][1]++; return; }
    if (npcs < 4096) { pcs[npcs][0] = pc; pcs[npcs++][1] = 1; }
}
static int cmp(const void *a, const void *b) {
    const unsigned long *x = a, *y = b; return x[1] < y[1] ? 1 : x[1] > y[1] ? -1 : 0;
}

static void run_s(double s) {
    /* the clock rate is read again each slice: the ROM raises the PLL */
    double left_s = s;
    double t0 = now_s();
    while (left_s > 0) {
        const double cps = palm_clocks_per_second();
        unsigned long want = (unsigned long)(left_s * cps) + 1;
        const unsigned long ask = want > (sampling ? 500 : 20000) ? (sampling ? 500 : 20000) : want;
        if (coalesce && have_latest && palm_pen_pending() == 0) { palm_pen(1, lx, ly); have_latest = 0; handed++; }
        const unsigned long got = palm_run(ask);
        const double ran = got / cps;
        if (got <= ask + ask / 16) { busy_seconds += ran; busy_cycles += got; if (sampling) sample_pc(); }
        left_s -= ran;
        emu_seconds += ran;
    }
    wall_busy += now_s() - t0;
    int a, b;
    if (palm_frame(lcd, 0, &a, &b)) changed = 1;
}

static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

static void chunk(FILE *f, const char *type, const uint8_t *data, uint32_t n) {
    uint8_t h[8];
    put32(h, n);
    memcpy(h + 4, type, 4);
    fwrite(h, 1, 8, f);
    if (n) fwrite(data, 1, n, f);
    uint32_t crc = crc32(crc32(0, (const uint8_t *)type, 4), data, n);
    put32(h, crc);
    fwrite(h, 1, 4, f);
}

/* 480x660: the LCD at 3x over the silkscreen at 3x, as the panel will draw
 * them, each pixel one of four greys. The silkscreen's own greys are cut to
 * four the same way display code must. */
static void shot(const char *path) {
    int a, b;
    palm_frame(lcd, 1, &a, &b);
    const int W = 480, H = 480 + SILK_H;
    static const uint8_t grey[4] = {255, 170, 85, 0};
    uLongf rawn = (uLongf)(W + 1) * H;
    uint8_t *raw = malloc(rawn), *z = malloc(compressBound(rawn));
    for (int y = 0; y < H; y++) {
        uint8_t *row = raw + y * (W + 1);
        row[0] = 0;
        for (int x = 0; x < W; x++) {
            int v;
            if (y < 480) v = grey[lcd[(y / 3) * PALM_LCD_W + x / 3]];
            else v = grey[(255 - SILK_GRAY[(y - 480) * SILK_W + x]) * 4 / 256];
            row[1 + x] = v;
        }
    }
    uLongf zn = compressBound(rawn);
    compress2(z, &zn, raw, rawn, 9);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); return; }
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    uint8_t ihdr[13];
    put32(ihdr, W);
    put32(ihdr + 4, H);
    ihdr[8] = 8; ihdr[9] = 0; ihdr[10] = ihdr[11] = ihdr[12] = 0;
    chunk(f, "IHDR", ihdr, 13);
    chunk(f, "IDAT", z, (uint32_t)zn);
    chunk(f, "IEND", 0, 0);
    fclose(f);
    free(raw);
    free(z);
    fprintf(stderr, "shot %s (bpp %d)\n", path, palm_frame_bpp());
}

static int button(const char *n) {
    static const char *names[] = {"app1", "app2", "app3", "app4", "up", "down", "power"};
    for (int i = 0; i < 7; i++)
        if (!strcmp(n, names[i])) return i;
    return -1;
}

/* PALM_SPEED: the fraction of a real Palm the board manages; a stroke's
 * samples then come every 10ms of the board's wall clock, which is
 * 10ms * speed of the Palm's. `settle` reports how long the picture took
 * to stand still after the pen came up, in the board's wall time. */
static double speed = 1;
int palm_pen_pending(void);
/* PALM_BURST: hand the samples over N at a time, as a board loop that
 * drains its queue only between long runs does. */
static int burst = 1, pending;

static void pen_sample(int x, int y) {
    if (coalesce) { lx = x; ly = y; have_latest = 1; run_s(0.01 * speed); return; }
    palm_pen(1, x, y);
    if (++pending >= burst) { run_s(0.01 * speed * pending); pending = 0; }
}

static void settle(void) {
    double t = 0, last = 0, drained = -1;
    changed = 0;
    while (t - last < 0.5 && t < 30) {
        run_s(0.01 * speed);
        t += 0.01;
        if (changed) { last = t; changed = 0; }
        if (drained < 0 && palm_pen_pending() == 0) drained = t;
    }
    fprintf(stderr, "settle: pen queue empty %.2f s, last change %.2f s of board time after the pen came up\n", drained, last);
}

static void stroke(const char *args) {
    int pts[64], n = 0;
    const char *p = args;
    char *e;
    while (n < 64) {
        long v = strtol(p, &e, 10);
        if (e == p) break;
        pts[n++] = (int)v;
        p = e;
    }
    if (n < 4) { fprintf(stderr, "stroke needs two points\n"); return; }
    for (int i = 0; i + 3 < n; i += 2) {
        int x0 = pts[i], y0 = pts[i + 1], x1 = pts[i + 2], y1 = pts[i + 3];
        int steps = (abs(x1 - x0) + abs(y1 - y0)) / 2 + 1;
        for (int s = 0; s < steps; s++) {
            pen_sample(x0 + (x1 - x0) * s / steps, y0 + (y1 - y0) * s / steps);
        }
    }
    pen_sample(pts[n - 2], pts[n - 1]);
    if (coalesce) { if (have_latest) palm_pen(1, lx, ly); have_latest = 0; fprintf(stderr, "stroke: %d positions handed over\n", handed + 1); handed = 0; }
    palm_pen(0, 0, 0);
    if (pending) { run_s(0.01 * speed * pending); pending = 0; }
    if (speed < 1) settle(); else run_s(0.3);
}

static int save(const char *path) {
    unsigned long ms, ss;
    unsigned char *m = palm_memory(&ms);
    const unsigned char *s = palm_savestate(&ss);
    FILE *f = fopen(path, "wb");
    if (!f || !s) return 0;
    fwrite(&ms, sizeof ms, 1, f); fwrite(&ss, sizeof ss, 1, f);
    fwrite(m, 1, ms, f); fwrite(s, 1, ss, f);
    fclose(f);
    return 1;
}

static int load(const char *path) {
    unsigned long ms, ss, mine;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    unsigned char *m = palm_memory(&mine);
    if (fread(&ms, sizeof ms, 1, f) != 1 || fread(&ss, sizeof ss, 1, f) != 1 || ms != mine) { fclose(f); return 0; }
    unsigned char *s = malloc(ss);
    int ok = fread(m, 1, ms, f) == ms && fread(s, 1, ss, f) == ss && palm_restore(s, ss);
    fclose(f);
    free(s);
    return ok;
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: palmhost ROM \"run 10; shot a.png\"\n"); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *rom = palm_rom_alloc(n);
    if (fread(rom, 1, n, f) != (size_t)n) return 1;
    fclose(f);
    coalesce = getenv("PALM_COALESCE") != 0;
    if (getenv("PALM_BURST")) burst = atoi(getenv("PALM_BURST"));
    if (getenv("PALM_SPEED")) speed = atof(getenv("PALM_SPEED"));
    if (getenv("PALM_ICONS")) {
        static PalmIcon ic[5];
        fprintf(stderr, "icons: %d\n", palm_rom_icons(rom, n, ic));
        for (int i = 0; i < 5; i++) {
            fprintf(stderr, "icon %d: %dx%d\n", i, ic[i].w, ic[i].h);
            for (int y = 0; y < ic[i].h; y++) {
                for (int x = 0; x < ic[i].w; x++) fputc(ic[i].px[y * ic[i].w + x] ? '#' : '.', stderr);
                fputc('\n', stderr);
            }
        }
    }
    if (getenv("PALM_DEVICE")) palm_set_device(getenv("PALM_DEVICE"));
    if (!palm_boot(rom, n)) return 1;
    fprintf(stderr, "booted, %lu clocks/s\n", palm_clocks_per_second());

    char *cmds = strdup(argv[2]), *save_p;
    for (char *c = strtok_r(cmds, ";", &save_p); c; c = strtok_r(0, ";", &save_p)) {
        while (*c == ' ') c++;
        char word[16] = "";
        int used = 0;
        sscanf(c, "%15s %n", word, &used);
        const char *arg = c + used;
        if (!strcmp(word, "run")) run_s(atof(arg));
        else if (!strcmp(word, "tap")) {
            int x, y;
            sscanf(arg, "%d %d", &x, &y);
            palm_pen(1, x, y); run_s(0.1);
            palm_pen(0, 0, 0); run_s(0.3);
        } else if (!strcmp(word, "stroke")) stroke(arg);
        else if (!strcmp(word, "btn")) {
            char name[16] = "";
            sscanf(arg, "%15s", name);
            int b = button(name);
            if (b < 0) { fprintf(stderr, "no button %s\n", name); continue; }
            palm_button(b, 1); run_s(0.2);
            palm_button(b, 0); run_s(0.3);
        } else if (!strcmp(word, "key")) {
            for (const char *k = arg; *k; k++) { palm_key((unsigned char)*k); run_s(0.15); }
        } else if (!strcmp(word, "shot")) {
            char name[256] = "";
            sscanf(arg, "%255s", name);
            shot(name);
        } else if (!strcmp(word, "where")) {
            if (!strncmp(arg, "on", 2)) { sampling = 1; npcs = 0; }
            else {
                sampling = 0;
                unsigned long tot = 0;
                for (int i = 0; i < npcs; i++) tot += pcs[i][1];
                qsort(pcs, npcs, sizeof pcs[0], cmp);
                for (int i = 0; i < npcs && i < 25; i++)
                    fprintf(stderr, "  pc %08lx  %5.1f%%\n", pcs[i][0], 100.0 * pcs[i][1] / tot);
            }
#ifdef PALM_COUNT_OPS
        } else if (!strcmp(word, "ops")) {
            char name[256] = "";
            sscanf(arg, "%255s", name);
            dump_ops(name);
#endif
        } else if (!strcmp(word, "busy")) {
            fprintf(stderr, "busy %s: %.3f s, %.1f M cycles (clock %.2f MHz)\n", arg, busy_seconds,
                    busy_cycles / 1e6, palm_clocks_per_second() / 1e6);
            busy_seconds = busy_cycles = 0;
        } else if (!strcmp(word, "status")) {
            fprintf(stderr, "power %d ui %d os 0x%lx bpp %d\n", palm_power_on(), palm_ui_ready(),
                    palm_os_version(), palm_frame_bpp());
        } else if (!strcmp(word, "install")) {
            FILE *d = fopen(arg, "rb");
            if (!d) { perror(arg); continue; }
            fseek(d, 0, SEEK_END);
            long dn = ftell(d);
            fseek(d, 0, SEEK_SET);
            unsigned char *db = malloc(dn);
            if (fread(db, 1, dn, d) != (size_t)dn) dn = 0;
            fclose(d);
            fprintf(stderr, "install %s: %d\n", arg, palm_install(db, dn));
            free(db);
            run_s(0.5);
        } else if (!strcmp(word, "save")) fprintf(stderr, "save %s\n", save(arg) ? "ok" : "FAILED");
        else if (!strcmp(word, "load")) fprintf(stderr, "load %s\n", load(arg) ? "ok" : "FAILED");
        else fprintf(stderr, "unknown: %s\n", c);
    }
    fprintf(stderr, "perf: %.1f emulated s in %.3f s of wall\n",
            emu_seconds, wall_busy);
    return 0;
}
