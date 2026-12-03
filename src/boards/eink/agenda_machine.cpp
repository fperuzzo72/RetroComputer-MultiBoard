/* agenda_machine.cpp - the owner's Agenda apps as one of the Paper Mono's
 * choices at boot, beside the computers.
 *
 * Not a machine, but the boot menu, the NVS choice and the board's tasks
 * all deal in Machines (machine.h), and a Machine whose run() is the
 * Agenda's loop fits them without a second path through main.cpp. What it
 * takes from the board is what a menu takes: the panel's canvas, and the
 * taps main.cpp queues while board_ui(1) holds (board_eink.h). So GPIO3 is
 * still a full refresh and, held, the way back to the boot menu, and a
 * finger held still is still a refresh.
 *
 * The apps themselves are Agenda-PaperS3's (lib/agenda/library.json builds
 * them from that checkout): its screens draw an upright 540x960 picture,
 * which agenda_view.cpp scales for this panel, held upright. Its data are
 * the same files as on the PaperS3, on this card (/agenda, /daylog,
 * /aniversarios, /dinheiro, /config); Sincronizar is its hw/net.cpp, the
 * Wi-Fi from the networks CrossPlay keeps in /.crosspoint/wifi.json.
 *
 * The exit tile (CrossPoint on the PaperS3) is "Menu" here, and restarts
 * into the boot menu. No BLE keyboard: the apps take none, and NimBLE's
 * internal RAM is what Sincronizar needs.
 */
#if HAVE_MACHINE_AGENDA

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <SDCardManager.h>
#include <esp_heap_caps.h>
#include <time.h>
#include "mbedtls/platform.h"

#include "machine.h"
#include "board_eink.h"
#include "canvas.h"
#include "panel_eink.h"
#include "eink_board.h"
#include "agenda_view.h"

#include "hw/net.h"
#include "store/agenda.h"
#include "store/birthdays.h"
#include "store/daylog.h"
#include "store/money.h"
#include "sync/caldav.h"
#include "sync/crosspoint_wifi.h"
#include <esp_mac.h>
#include "ui/app.h"
#include "ui/canvas.h"
#include "ui/kit.h"

/* The card, as Agenda-PaperS3's main.cpp has it: folders made as needed, a
 * write to path.tmp renamed over the old file. */
struct CardStorage : Storage {
    bool read(const std::string &path, std::string *out) override {
        FsFile f = SDCardManager::getInstance().open(path.c_str());
        if (!f) return false;
        const size_t n = f.fileSize();
        out->resize(n);
        const bool ok = n == 0 || f.read((uint8_t *)&(*out)[0], n) == (int)n;
        f.close();
        return ok;
    }
    bool write_atomic(const std::string &path, const std::string &data) override {
        SDCardManager &sd = SDCardManager::getInstance();
        const size_t slash = path.rfind('/');
        if (slash != std::string::npos && slash > 0) sd.mkdir(path.substr(0, slash).c_str(), true);
        const std::string tmp = path + ".tmp";
        FsFile f = sd.open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
        if (!f) { Serial.printf("agenda: cannot create %s\n", tmp.c_str()); return false; }
        bool ok = f.write((const uint8_t *)data.data(), data.size()) == data.size();
        ok = f.close() && ok;
        if (ok) {
            if (sd.exists(path.c_str())) sd.remove(path.c_str());
            ok = sd.rename(tmp.c_str(), path.c_str());
        }
        Serial.printf("agenda: %s %s, %u bytes\n", ok ? "saved" : "SAVE FAILED", path.c_str(), (unsigned)data.size());
        return ok;
    }
    bool list(const std::string &dir, std::vector<std::string> *names) override {
        FsFile d = SDCardManager::getInstance().open(dir.c_str());
        if (!d || !d.isDirectory()) return false;
        char name[128];
        for (FsFile f = d.openNextFile(); f; f = d.openNextFile()) {
            f.getName(name, sizeof name);
            names->push_back(name);
            f.close();
        }
        d.close();
        return true;
    }
};

static CardStorage card;
Storage *agenda_card_storage(void) { return &card; }  /* the Palm's Date Book reads it (palm_datebook.h) */
static Agenda agenda(&card);
static DayLog daylog(&card);
static Birthdays birthdays(&card);
static Money money(&card);

static uint8_t *picture;            /* the Agenda's, gfx::STRIDE x gfx::H */
static volatile bool is_ready;
static volatile bool want_sync_test, want_reload, want_scan, want_wifi_test;
static uint32_t wifi_t0;
static volatile int threshold = AGENDA_THRESHOLD;
static volatile bool want_redraw;
static unsigned long draws;

static void local_now(Date *d, int *minutes)
{
    const time_t t = time(nullptr);
    struct tm l;
    localtime_r(&t, &l);
    *d = Date{l.tm_year + 1900, l.tm_mon + 1, l.tm_mday};
    *minutes = l.tm_hour * 60 + l.tm_min;
}

/* /agenda/timezone, as on the PaperS3; clock.cpp has set Brasilia's. */
static void timezone_from_card(void)
{
    std::string tz;
    if (!card.read("/agenda/timezone", &tz)) return;
    const size_t end = tz.find_first_of("\r\n");
    if (end != std::string::npos) tz.resize(end);
    if (tz.empty() || tz.size() > 60) return;
    static char keep[64];
    strcpy(keep, tz.c_str());
    setenv("TZ", keep, 1);
    tzset();
    Serial.printf("agenda: time zone %s, from the card\n", keep);
}

/* The app in use, kept in NVS as on the PaperS3 (same namespace and key,
 * this device's own NVS). */
static int last_app(void)
{
    Preferences prefs;
    if (!prefs.begin("agenda", true)) return APP_ID_AGENDA;
    const int a = prefs.getInt("app", APP_ID_AGENDA);
    prefs.end();
    return a;
}

static void remember_app(void)
{
    static int saved = -1;
    const int a = app_current();
    if (a == saved) return;
    Preferences prefs;
    if (!prefs.begin("agenda", false)) return;
    if (prefs.getInt("app", -1) != a) prefs.putInt("app", a);
    prefs.end();
    saved = a;
}

/* The picture onto the panel's canvas; panel_service() refreshes when it
 * differs from what is on the glass. A clean is the panel's full refresh. */
static void show(int flags)
{
    panel_canvas_lock();
    agenda_view_draw(picture, panel_canvas(), threshold);
    panel_canvas_unlock();
    if (flags & APP_CLEAN) panel_request_full();
    draws++;
}

/* An alarm's reminder: three short beeps every 3 s for two minutes, as on
 * the PaperS3, on the buzzer's pin (the Spectrum's beeper.c drives it by
 * RMT, but only while the Spectrum runs). */
static void ring(bool up, uint32_t ms)
{
    static uint32_t since;
    static bool on, attached;
    if (!up) {
        if (on) { ledcWriteTone(EINK_BEEPER_PIN, 0); on = false; }
        since = 0;
        return;
    }
    if (!attached) attached = ledcAttach(EINK_BEEPER_PIN, 2000, 10);
    if (!attached) return;
    if (!since) since = ms ? ms : 1;
    const uint32_t t = ms - since;
    const uint32_t phase = t % 3000;
    const bool want = t < 120000 && phase < 750 && phase % 300 < 150;
    if (want && !on) { ledcWriteTone(EINK_BEEPER_PIN, 2000); on = true; }
    if (!want && on) { ledcWriteTone(EINK_BEEPER_PIN, 0); on = false; }
}

/* Sincronizar: Agenda-PaperS3's net_sync, each step on the screen. dry
 * (SYNC TESTE on the console) sends and writes nothing, and logs what it
 * would do. Taps made meanwhile are dropped. */
static int run_sync(bool dry)
{
    const auto progress = [](const std::string &s) {
        Serial.printf("[sync] %s\n", s.c_str());
        if (app_sync_status(s)) show(APP_CHANGED);
    };
    Date today;
    int now;
    local_now(&today, &now);
    std::string summary;
    Serial.printf("[sync] %s, internal free %u (largest %u)\n", dry ? "TEST: nothing is sent or written" : "start",
                  heap_caps_get_free_size(MALLOC_CAP_INTERNAL), heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    const uint32_t t0 = millis();
    wifi_t0 = t0;
    const bool ok = net_sync(&card, today, now, progress, &summary, dry);
    heap_caps_malloc_extmem_enable(16);
    Serial.printf("[sync] %s: %s, %u ms, internal free %u (largest %u)\n", ok ? "done" : "FAILED", summary.c_str(),
                  (unsigned)(millis() - t0), heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    int x, y;
    while (board_take_tap(&x, &y, 0)) {}
    int r = app_reload();
    std::string when;
    if (ok) {
        std::string cloud;
        if (card.read(ICLOUD_PATH, &cloud)) when = icloud_when(cloud.substr(0, 64));
    }
    const std::string head = dry ? "Teste: " : "";
    r |= app_sync_status(ok ? head + "feito \xC3\xA0s " + hhmm(now) + ": " + summary
                            : head + "n\xC3\xA3o sincronizou: " + summary, when);
    return r | APP_CHANGED | APP_CLEAN;
}

/* TLS in PSRAM. This framework builds mbedTLS to allocate in internal RAM
 * only (CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC), and the RetroComputer leaves
 * too little of it: the first SYNC TESTE that reached Wi-Fi failed the
 * handshake with 21kB internal free, 11kB the largest block (-32512,
 * "Memory allocation failed", 2026-11-30). The PaperS3's own Agenda had
 * 138kB there. mbedTLS takes another allocator; internal stays the
 * fallback. */
static void *tls_calloc(size_t n, size_t size)
{
    void *p = heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_calloc(n, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

/* Why Wi-Fi did not connect, which net_sync's status code does not say:
 * the iPhone's hotspot stayed at status 0 for 15s on some tries and
 * connected on others (2026-11-30). Every disconnect with its reason
 * (esp_wifi's wifi_err_reason_t: 201 no AP found, 15 four-way handshake
 * timeout, 2 auth expired, 204 handshake failed...), and `wifi scan`
 * lists what the radio sees. */
static void wifi_event(arduino_event_id_t event, arduino_event_info_t info)
{
    if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED)
        Serial.printf("[wifi] disconnected from %.*s, reason %u, rssi %d\n", info.wifi_sta_disconnected.ssid_len,
                      (const char *)info.wifi_sta_disconnected.ssid, info.wifi_sta_disconnected.reason,
                      info.wifi_sta_disconnected.rssi);
    else if (event == ARDUINO_EVENT_WIFI_STA_CONNECTED)
        Serial.printf("[wifi] associated with %.*s, channel %u\n", info.wifi_sta_connected.ssid_len,
                      (const char *)info.wifi_sta_connected.ssid, info.wifi_sta_connected.channel);
    else if (event == ARDUINO_EVENT_WIFI_STA_START)
        Serial.println("[wifi] station started");
    else if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP)
        Serial.printf("[wifi] got IP " IPSTR " after %lu ms\n", IP2STR(&info.got_ip.ip_info.ip),
                      (unsigned long)(millis() - wifi_t0));
    if (event == ARDUINO_EVENT_WIFI_STA_CONNECTED)
        Serial.printf("[wifi]   (associated after %lu ms)\n", (unsigned long)(millis() - wifi_t0));
}

static void wifi_scan(void)
{
    WiFi.mode(WIFI_STA);
    const int n = WiFi.scanNetworks();
    Serial.printf("[wifi] scan: %d network(s)\n", n);
    for (int i = 0; i < n; i++)
        Serial.printf("[wifi]   %-32s ch %2d  %4d dBm  auth %d\n", WiFi.SSID(i).c_str(), WiFi.channel(i), WiFi.RSSI(i),
                      (int)WiFi.encryptionType(i));
    WiFi.scanDelete();
    WiFi.mode(WIFI_OFF);
    Serial.printf("[wifi] off, internal free %u (largest %u)\n", heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
}

/* `wifi teste`: the first network CrossPlay knows, joined the way
 * net_sync joins it, but waited for up to 60s, every step timed: how long
 * the iPhone's hotspot takes to hand out an address. The password is
 * decoded here, on the device, and never printed. */
static void wifi_test(void)
{
    std::string json;
    if (!card.read(CROSSPOINT_WIFI_PATH, &json)) { Serial.println("[wifi] no wifi.json"); return; }
    uint8_t mac[6] = {};
    esp_efuse_mac_get_default(mac);
    const auto nets = crosspoint_wifi(json, mac);
    json.clear();
    if (nets.empty()) { Serial.println("[wifi] no network in wifi.json"); return; }
    WiFi.mode(WIFI_STA);
    wifi_t0 = millis();
    Serial.printf("[wifi] joining %s, waiting up to 60s\n", nets[0].first.c_str());
    WiFi.begin(nets[0].first.c_str(), nets[0].second.c_str());
    while (WiFi.status() != WL_CONNECTED && millis() - wifi_t0 < 60000) delay(100);
    Serial.printf("[wifi] %s after %lu ms (status %d)\n", WiFi.status() == WL_CONNECTED ? "connected" : "NOT connected",
                  (unsigned long)(millis() - wifi_t0), (int)WiFi.status());
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
}

/* The power button (board_eink.h): DESLIGADO where the bottom bar's
 * buttons are (Hoje, Compr., the clock, Início), so the panel, which keeps
 * its picture with no power, says the device is off; the board then cleans
 * the panel with a full refresh and cuts the power. */
static void power_off(void)
{
    const uint32_t t0 = millis();
    Serial.println("agenda: switching off");
    gfx::set_landscape(false);
    gfx::fill(0, kit::BAR_Y, gfx::W, gfx::H - kit::BAR_Y, false);
    gfx::fill(0, kit::BAR_Y, gfx::W, 2, true);
    gfx::text_centered(kit::kAgendaBodyBoldFont, "DESLIGADO", 0, kit::BAR_Y + 2, gfx::W, gfx::H - kit::BAR_Y - 2, true);
    show(APP_CHANGED);
    Serial.printf("agenda: DESLIGADO drawn in %lu ms\n", (unsigned long)(millis() - t0));
    board_power_off();
}

static void a_run(void)
{
    WiFi.onEvent(wifi_event);
    mbedtls_platform_set_calloc_free(tls_calloc, free);
    picture = (uint8_t *)heap_caps_malloc(gfx::STRIDE * gfx::H, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!picture || !agenda_view_begin()) {
        Serial.println("agenda: no memory for the picture");
        for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
    }
    /* Everything from 16 bytes up into PSRAM while the Agenda runs: its
     * thousands of small strings (titles, notes, UIDs) would otherwise sit
     * in the internal RAM Wi-Fi and TLS need, and here no emulator shares
     * the board with it. net_sync does the same for its own run and puts
     * it back to 4096 at the end, so run_sync() sets it again. */
    heap_caps_malloc_extmem_enable(16);
    timezone_from_card();
    is_ready = true;
    board_ui(1);

    Date today;
    int now;
    local_now(&today, &now);
    app_begin(picture, &agenda, today, now, &daylog, last_app(), &birthdays, &money);
    std::string cloud;
    if (card.read(ICLOUD_PATH, &cloud)) app_sync_status("", icloud_when(cloud.substr(0, 64)));
    cloud.clear();
    show(APP_CLEAN);
    Serial.printf("agenda: up, internal free %u (largest %u), PSRAM %u\n",
                  heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                  heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    uint32_t last_tick = 0;
    for (;;) {
        int r = 0, x, y, ax, ay;
        bool touched = false;
        /* taps come when the finger lifts (main.cpp), so down and up at once */
        if (board_take_tap(&x, &y, 50)) {
            do {
                if (!agenda_view_touch(x, y, &ax, &ay)) continue;
                r |= app_touch(true, ax, ay);
                r |= app_touch(false, ax, ay);
                touched = true;
            } while (!(r & APP_EXIT) && board_take_tap(&x, &y, 0));
        }
        const uint32_t ms = millis();
        if (ms - last_tick > 1000) {
            last_tick = ms;
            local_now(&today, &now);
            r |= app_tick(today, now);
        }
        if (board_power_off_pending()) power_off();
        if (want_reload) { want_reload = false; r |= app_reload(); }
        if (want_redraw) { want_redraw = false; r |= APP_CHANGED | APP_CLEAN; }
        if (touched) remember_app();
        if (r & APP_EXIT) {
            Serial.println("agenda: Menu, restarting into the boot menu");
            delay(300);
            esp_restart();
        }
        if (r & APP_SYNC) r |= run_sync(false);
        if (want_sync_test) { want_sync_test = false; r |= run_sync(true); }
        if (want_scan) { want_scan = false; wifi_scan(); }
        if (want_wifi_test) { want_wifi_test = false; wifi_test(); }
        ring(app_alarm_up(), ms);
        if (r & (APP_CHANGED | APP_CLEAN)) show(r);
    }
}

static int a_prealloc(void) { return 1; }
static int a_ready(void) { return is_ready; }
static unsigned long a_frames(void) { return draws; }
static int a_type(const char *text) { (void)text; return 0; }
static int a_typing(void) { return 0; }
static int a_screen_row(int row, uint8_t *out, int max) { (void)row; (void)out; (void)max; return 0; }
static const char *a_screen_mode(void) { return "agenda"; }
static int a_char_pattern(int code, uint8_t *rows8) { (void)code; (void)rows8; return 0; }
static int a_peek(int addr) { (void)addr; return -1; }
static void a_set_sound(int on) { (void)on; }
static int a_sound_on(void) { return 1; }
static int a_entry_count(void) { return 1; }
static const char *a_entry_name(int i) { (void)i; return "Agenda"; }
static void a_select_entry(int i) { (void)i; }
static int a_selected_entry(void) { return 0; }
static void a_switch_to(int entry) { (void)entry; }

/*   SYNC TESTE      Sincronizar without sending or writing anything: the
 *                   decisions, logged (run it before a real one)
 *   wifi scan       the networks the radio sees, channel, signal, auth
 *   wifi teste      join the first known network, timed, up to 60s
 *   agenda reload   read the card again (after `put`)
 *   agenda limiar N the threshold from grey to black, 0-255 */
static int a_debug_command(const char *line)
{
    int n;
    if (!strcmp(line, "SYNC TESTE") || !strcmp(line, "sync teste")) {
        want_sync_test = true;
        return 1;
    }
    if (!strcmp(line, "wifi teste")) {
        want_wifi_test = true;
        return 1;
    }
    if (!strcmp(line, "wifi scan")) {
        want_scan = true;
        return 1;
    }
    if (!strcmp(line, "agenda reload")) {
        want_reload = true;
        return 1;
    }
    if (sscanf(line, "agenda limiar %d", &n) == 1 && n >= 0 && n <= 256) {
        threshold = n;
        want_redraw = true;
        Serial.printf("agenda: threshold %d\n", n);
        return 1;
    }
    if (!strcmp(line, "s")) {
        Serial.printf("agenda: %lu pictures drawn, app %d, threshold %d\n", draws, is_ready ? app_current() : -1,
                      threshold);
        return 1;
    }
    return 0;
}

static const char *a_debug_help(void)
{
    return "SYNC TESTE | wifi scan | agenda reload | agenda limiar N";
}

extern "C" const Machine agenda_machine = {
    "Agenda",
    1,
    a_prealloc, a_run, a_ready, a_frames,
    NULL /* no keyboard: main.cpp leaves BLE off */, a_type, a_typing,
    a_screen_row, a_screen_mode, a_char_pattern, a_peek, NULL,
    a_set_sound, a_sound_on,
    a_entry_count, a_entry_name, a_select_entry, a_selected_entry, a_switch_to,
    a_debug_command, a_debug_help,
    NULL,
};

#endif
