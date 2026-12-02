/* frontlight.cpp - the Paper Mono's frontlight at the level CrossPlay, in the
 * other app slot, left it.
 *
 * The owner sets the light in CrossPlay; switching to this firmware is a
 * restart, and the light went out. CrossPlay keeps its choice in
 * /.crosspoint/settings.json on the same card ("frontlightOn",
 * "frontlightBrightness" 0-100, a percentage on freeink-sdk's perceptual
 * curve) and turns it on at boot through the same FrontlightManager
 * (CrossPlay's lib/hal/HalFrontlight.cpp): the same numbers give the same
 * light. Read once at boot; nothing here changes it (the owner's choice,
 * 2026-12-02: no buttons for it). */
#include "frontlight.h"
#include "eink_board.h"

#if EINK_POWER_BUTTON   /* the Paper Mono, the only board here with a light */
#include <Arduino.h>
#include <FrontlightManager.h>
#include <SDCardManager.h>

static FrontlightManager light;
static bool lit;

/* "key": number, out of CrossPlay's JSON; -1 when it is not there. */
static int json_int(const char *json, const char *key)
{
    char pat[48];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return -1;
    p += strlen(pat);
    while (*p == ' ' || *p == ':') p++;
    if (*p < '0' || *p > '9') return -1;
    return atoi(p);
}

void frontlight_begin(void)
{
    static char buf[4096];
    FsFile f = SDCardManager::getInstance().open("/.crosspoint/settings.json", O_RDONLY);
    if (!f) { Serial.println("light: no CrossPlay settings, left off"); return; }
    const int n = f.read(buf, sizeof buf - 1);
    f.close();
    buf[n > 0 ? n : 0] = 0;
    const int on = json_int(buf, "frontlightOn");
    const int level = json_int(buf, "frontlightBrightness");
    if (on <= 0 || level <= 0) { Serial.printf("light: off, as CrossPlay left it (on %d, %d%%)\n", on, level); return; }
    if (!light.begin()) { Serial.println("light: would not start"); return; }
    light.setBrightness((uint8_t)(level > 100 ? 100 : level));
    lit = true;
    Serial.printf("light: %d%%, as CrossPlay left it\n", level);
}

void frontlight_off(void)
{
    if (lit) light.setBrightness(0);
    lit = false;
}

#else
void frontlight_begin(void) {}
void frontlight_off(void) {}
#endif
