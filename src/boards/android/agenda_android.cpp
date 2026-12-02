/* agenda_android.cpp - the owner's Agenda apps on the Android board (the
 * HiBreak, the Boox Mini C), as one of its machines.
 *
 * The same apps as on the Paper Mono (src/boards/eink/agenda_machine.cpp),
 * from the same Agenda-PaperS3 checkout, with this board's means:
 *
 *   picture   the Agenda's upright 540x960, one bit, handed over as RGB565
 *             and shown filling the panel at any scale, held upright
 *             (display_set_fit, display_set_portrait)
 *   touch     every finger down and up where it is (retro_board_tap_hook);
 *             a tap acts when the finger lifts, as on the boards
 *   card      the board's card folder (RETRO_CARD): agenda/, daylog/,
 *             aniversarios/, dinheiro/, config/, as on the PaperS3's card
 *   network   HTTPS by the platform (retro_board_http: Kotlin, the
 *             system's certificates and Wi-Fi); no Wi-Fi list to try
 *   exit      "Menu" opens the app's own menu, to another computer
 *   test      with agenda/sync-teste on the card, as on the Kindle,
 *             Sincronizar only logs what it would do (logcat "[sync]")
 *
 * No keyboard: the apps type on their own on-screen one. No alarm sound.
 */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>

#include <string>
#include <vector>

#include "machine.h"
#include "display.h"
#include "selector.h"
#include "retro_board.h"
#include "nvs.h"

#include "store/agenda.h"
#include "store/birthdays.h"
#include "store/daylog.h"
#include "store/money.h"
#include "sync/caldav.h"
#include "ui/app.h"
#include "ui/canvas.h"

/* --- the card ------------------------------------------------------------- */

static std::string card_root;

static std::string on_card(const std::string &path) { return card_root + path; }

static void mkdirs(const std::string &dir)
{
    for (size_t i = 1; i <= dir.size(); i++)
        if (i == dir.size() || dir[i] == '/') mkdir(dir.substr(0, i).c_str(), 0775);
}

/* Agenda-PaperS3's Storage over plain files: a write to path.tmp renamed
 * over the old file, folders made as needed. */
struct FolderStorage : Storage {
    bool read(const std::string &path, std::string *out) override {
        FILE *f = fopen(on_card(path).c_str(), "rb");
        if (!f) return false;
        out->clear();
        char buf[16384];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) out->append(buf, n);
        fclose(f);
        return true;
    }
    bool write_atomic(const std::string &path, const std::string &data) override {
        const std::string full = on_card(path), tmp = full + ".tmp";
        const size_t slash = full.rfind('/');
        if (slash != std::string::npos) mkdirs(full.substr(0, slash));
        FILE *f = fopen(tmp.c_str(), "wb");
        if (!f) { printf("agenda: cannot create %s (%d)\n", tmp.c_str(), errno); return false; }
        bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
        ok = fclose(f) == 0 && ok;
        if (ok) ok = rename(tmp.c_str(), full.c_str()) == 0;
        printf("agenda: %s %s, %u bytes\n", ok ? "saved" : "SAVE FAILED", path.c_str(), (unsigned)data.size());
        return ok;
    }
    bool list(const std::string &dir, std::vector<std::string> *names) override {
        DIR *d = opendir(on_card(dir).c_str());
        if (!d) return false;
        while (struct dirent *e = readdir(d))
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) names->push_back(e->d_name);
        closedir(d);
        return true;
    }
};

static FolderStorage card;
static Agenda agenda(&card);
static DayLog daylog(&card);
static Birthdays birthdays(&card);
static Money money(&card);

/* --- the picture ------------------------------------------------------------ */

static uint8_t picture[gfx::STRIDE * gfx::H];   /* the Agenda's: 1 bit, 1 = white */
static uint16_t rgb[gfx::W * gfx::H];
static unsigned long draws;

static void show(void)
{
    for (int y = 0; y < gfx::H; y++) {
        const uint8_t *row = picture + y * gfx::STRIDE;
        uint16_t *out = rgb + y * gfx::W;
        for (int x = 0; x < gfx::W; x++) out[x] = (row[x >> 3] & (0x80 >> (x & 7))) ? 0xFFFF : 0x0000;
    }
    display_write_rgb565(rgb, gfx::W, gfx::H);
    /* The bands beside the picture where the panel's shape is not the
     * Agenda's (the Mini C's 3:4 is wider than 540x960): white, as the
     * paper, not the black display_write_rgb565 leaves (owner, 2026-12-02). */
    display_fill_panel(0xFFFF);
    draws++;
}

/* --- touch: the platform's thread queues, the Agenda's takes --------------- */

struct Tap { int x, y; };
static pthread_mutex_t tap_lock = PTHREAD_MUTEX_INITIALIZER;
static std::vector<Tap> taps;

static void on_tap(int down, int x, int y)
{
    if (down) return;   /* acts when the finger lifts, as on the boards */
    if (x < 0 || y < 0 || x >= gfx::W || y >= gfx::H) return;
    pthread_mutex_lock(&tap_lock);
    if (taps.size() < 32) taps.push_back({x, y});
    pthread_mutex_unlock(&tap_lock);
}

/* --- time, and the app in use ------------------------------------------------ */

static void local_now(Date *d, int *minutes)
{
    const time_t t = time(nullptr);
    struct tm l;
    localtime_r(&t, &l);
    *d = Date{l.tm_year + 1900, l.tm_mon + 1, l.tm_mday};
    *minutes = l.tm_hour * 60 + l.tm_min;
}

static int last_app(void)
{
    nvs_handle_t h;
    int32_t v = APP_ID_AGENDA;
    if (nvs_open("agenda", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_i32(h, "app", &v);
        nvs_close(h);
    }
    return v;
}

static void remember_app(void)
{
    static int saved = -1;
    const int a = app_current();
    if (a == saved) return;
    nvs_handle_t h;
    if (nvs_open("agenda", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i32(h, "app", a);
    nvs_commit(h);
    nvs_close(h);
    saved = a;
}

/* --- Sincronizar --------------------------------------------------------------- */

struct BoardHttp : Http {
    std::string user, password;
    int request(const std::string &method, const std::string &url, const std::string &depth,
                const std::string &type, const std::string &body, std::string *response) override {
        response->clear();
        if (!retro_board_http) return -1;
        char *resp = nullptr;
        size_t len = 0;
        const int st = retro_board_http(method.c_str(), url.c_str(), depth.c_str(), type.c_str(), user.c_str(),
                                        password.c_str(), body.data(), body.size(), &resp, &len);
        if (resp) { response->assign(resp, len); free(resp); }
        printf("[sync] %s %s -> %d, %u bytes\n", method.c_str(), url.c_str(), st, (unsigned)response->size());
        return st;
    }
};

static volatile bool want_sync_test;

/* dry (SYNC TESTE on the console): the decisions logged, nothing sent or
 * written. */
static int run_sync(bool dry)
{
    const auto progress = [](const std::string &s) {
        printf("[sync] %s\n", s.c_str());
        if (app_sync_status(s)) show();
    };
    sync_log = [](const std::string &s) { printf("[sync] %s\n", s.c_str()); };
    Date today;
    int now;
    local_now(&today, &now);
    std::string summary, text;
    bool ok = false;
    SyncConfig cfg;
    if (!retro_board_http) summary = "sem rede neste aparelho";
    else if (!card.read(SYNC_CONFIG_PATH, &text)) summary = std::string("falta ") + SYNC_CONFIG_PATH;
    else if (parse_sync_config(text, &cfg, &summary)) {
        text.clear();
        progress("Conectando ao iCloud...");
        BoardHttp http;
        http.user = cfg.user;
        http.password = cfg.password;
        const auto new_uid = []() {
            char b[48];
            snprintf(b, sizeof b, "AGENDA-%08lX%08lX%08lX%08lX", (unsigned long)arc4random(), (unsigned long)arc4random(),
                     (unsigned long)arc4random(), (unsigned long)arc4random());
            return std::string(b);
        };
        ok = icloud_sync(&http, &card, cfg, today, now, new_uid, progress, &summary, dry);
    }
    printf("[sync] %s: %s\n", ok ? "done" : "FAILED", summary.c_str());
    pthread_mutex_lock(&tap_lock);
    taps.clear();
    pthread_mutex_unlock(&tap_lock);
    int r = app_reload();
    std::string when;
    if (ok) {
        std::string cloud;
        if (card.read(ICLOUD_PATH, &cloud)) when = icloud_when(cloud.substr(0, 64));
    }
    const std::string head = dry ? "Teste: " : "";
    r |= app_sync_status(ok ? head + "feito \xC3\xA0s " + hhmm(now) + ": " + summary
                            : head + "n\xC3\xA3o sincronizou: " + summary, when);
    return r | APP_CHANGED;
}

/* --- the machine ---------------------------------------------------------------- */

static volatile bool is_ready;

static void a_run(void)
{
    const char *root = getenv("RETRO_CARD");
    card_root = root ? root : ".";
    if (!card_root.empty() && card_root.back() == '/') card_root.pop_back();
    printf("agenda: card %s\n", card_root.c_str());
    retro_board_tap_hook = on_tap;
    is_ready = true;

    Date today;
    int now;
    local_now(&today, &now);
    app_begin(picture, &agenda, today, now, &daylog, last_app(), &birthdays, &money);
    std::string cloud;
    if (card.read(ICLOUD_PATH, &cloud)) app_sync_status("", icloud_when(cloud.substr(0, 64)));
    cloud.clear();
    show();

    time_t last_tick = 0;
    for (;;) {
        int r = 0;
        bool touched = false;
        std::vector<Tap> got;
        pthread_mutex_lock(&tap_lock);
        got.swap(taps);
        pthread_mutex_unlock(&tap_lock);
        for (const Tap &t : got) {
            r |= app_touch(true, t.x, t.y);
            r |= app_touch(false, t.x, t.y);
            touched = true;
            if (r & APP_EXIT) break;
        }
        const time_t s = time(nullptr);
        if (s != last_tick) {
            last_tick = s;
            local_now(&today, &now);
            r |= app_tick(today, now);
        }
        if (touched) remember_app();
        if (r & APP_EXIT) {
            /* "Menu": the app's own menu, which can go to another computer;
             * back from it, the Agenda as it was */
            selector_open();
            while (selector_active()) {
                selector_frame();
                usleep(50000);
            }
            r |= APP_CHANGED;
        }
        if (r & APP_SYNC) {
            /* agenda/sync-teste on the card, as on the Kindle: the tile
             * only shows what it would do */
            std::string flag;
            r |= run_sync(card.read("/agenda/sync-teste", &flag));
        }
        if (want_sync_test) { want_sync_test = false; r |= run_sync(true); }
        if (r & (APP_CHANGED | APP_CLEAN)) show();
        usleep(got.empty() ? 30000 : 1000);
    }
}

static int a_prealloc(void)
{
    /* before run() is on its thread: the platform asks for the orientation
     * as soon as the machine is chosen */
    display_set_portrait(1);
    display_set_fit(1);
    return 1;
}
static int a_ready(void) { return is_ready; }
static unsigned long a_frames(void) { return draws; }
static void a_hid(const uint8_t report[8]) { (void)report; }
static int a_type(const char *text) { (void)text; return 0; }
static int a_typing(void) { return 0; }
static int a_screen_row(int row, uint8_t *out, int max) { (void)row; (void)out; (void)max; return 0; }
static const char *a_screen_mode(void) { return "agenda"; }
static int a_char_pattern(int code, uint8_t *rows8) { (void)code; (void)rows8; return 0; }
static int a_peek(int addr) { (void)addr; return -1; }
static void a_set_sound(int on) { (void)on; }
static int a_sound_on(void) { return 0; }
static int a_entry_count(void) { return 1; }
static const char *a_entry_name(int i) { (void)i; return "Agenda"; }
static void a_select_entry(int i) { (void)i; }
static int a_selected_entry(void) { return 0; }
static void a_switch_to(int entry) { (void)entry; }
static int a_debug_command(const char *line)
{
    if (!strcmp(line, "SYNC TESTE")) { want_sync_test = true; return 1; }
    return 0;
}
static const char *a_debug_help(void) { return "SYNC TESTE"; }

extern "C" const Machine agenda_machine = {
    "Agenda",
    1,
    a_prealloc, a_run, a_ready, a_frames,
    a_hid, a_type, a_typing,
    a_screen_row, a_screen_mode, a_char_pattern, a_peek, NULL,
    a_set_sound, a_sound_on,
    a_entry_count, a_entry_name, a_select_entry, a_selected_entry, a_switch_to,
    a_debug_command, a_debug_help,
    NULL,
};
