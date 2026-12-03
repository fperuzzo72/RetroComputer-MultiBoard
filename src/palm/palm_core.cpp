// palm_core.cpp - the C interface of palm_core.h over CloudpilotEmu.
//
// Built with the core's flags and include paths (tools/palm_core.py on the
// boards, tools/palmhost/build.sh on the Mac). No Arduino.h: its global
// map() collides with std::map under the core's `using namespace std`, and
// its `word` with everybody's.
//
// After palm-emulator's papers3/glue/palm_glue.cpp (the same owner's).
#include "palm_core.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>

#include "ButtonEvent.h"
#include "DbInstaller.h"
#include "EmCommon.h"
#include "EmDevice.h"
#include "EmHAL.h"
#include "EmROMReader.h"
#include "EmSession.h"
#include "EmSystemState.h"
#include "Frame.h"
#include "KeyboardEvent.h"
#include "Nibbler.h"
#include "PenEvent.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"

// The two 64K-entry tables the core would keep in .bss (256 KB each on a
// 32-bit target, more than the internal RAM there is), placed by hand (see
// patches/cloudpilot/heap-tables.patch). The opcode table is read for
// every instruction: internal RAM if it fits, PSRAM if not.
extern "C" void* PalmTableAlloc(unsigned long bytes, const char* what) {
    const bool opcodes = std::string(what) == "opcode table";
    void* p = opcodes ? heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) : nullptr;
    const char* where = "internal";
    if (!p) { p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); where = "PSRAM"; }
    printf("palm: %s, %lu bytes in %s%s\n", what, bytes, where, p ? "" : " FAILED");
    return p;
}

// stacktrace.cpp is Unix-only (execinfo); the core uses it only to
// decorate assertion messages.
std::string Backtrace(int) { return "(no backtrace here)"; }
#endif

using namespace std;

// The ROM is read into a buffer with room in front for the small ROM the
// ROM bank dummies up for a big-ROM-only image (a Palm V's), and the bank
// is handed that very buffer (PalmRomImage, from
// patches/cloudpilot/esp32.patch): one copy of the ROM. With two, the
// first boot on the Paper Mono found 1.46 MB of PSRAM free but no block
// over 737 kB, and the second copy wants 1.31 MB in one piece.
static const size_t ROM_SMALL = 0x8000;
static unsigned char* gRomReserve;
static bool gRomAdopted;

extern "C" unsigned char* palm_rom_alloc(unsigned long size) {
    gRomReserve = new (nothrow) unsigned char[size + ROM_SMALL];
    gRomAdopted = false;
    return gRomReserve ? gRomReserve + ROM_SMALL : nullptr;
}

uint8* PalmRomImage(size_t total, const uint8* buffer, size_t offset) {
    if (gRomReserve && offset == ROM_SMALL && buffer == gRomReserve + ROM_SMALL) {
        gRomAdopted = true;
        return gRomReserve;
    }
    return new uint8[total];
}

static void rom_free(void) {
    if (!gRomAdopted) delete[] gRomReserve;
    gRomReserve = nullptr;
}

// After palm-emulator's palm_ui_load_icons (papers3/glue/palm_ui.cpp).
extern "C" int palm_rom_icons(const unsigned char* rom, unsigned long size, PalmIcon out[5]) {
    for (int i = 0; i < 5; i++) out[i].w = out[i].h = 0;
    EmROMReader reader(const_cast<uint8*>(rom), size);
    if (!reader.Read()) return 0;
    int found = 0;
    for (auto& db : reader.Databases()) {
        if (db.Name() != "Buttons") continue;
        for (auto& it : db.Items()) {
            if (it.Type() != 'Tbmp' || it.ID() < 1000 || it.ID() > 1004 || !it.Chunk()) continue;
            const uint8* p = (const uint8*)it.Chunk()->GetPtr();
            const int w = p[0] << 8 | p[1], h = p[2] << 8 | p[3], rb = p[4] << 8 | p[5];
            const int flags = p[6] << 8 | p[7], depth = p[8] ? p[8] : 1;
            if (depth != 1 || (flags & 0x8000) || w > 32 || h > 32) continue;
            PalmIcon& ic = out[it.ID() - 1000];
            ic.w = w; ic.h = h;
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++) ic.px[y * w + x] = (p[16 + y * rb + x / 8] >> (7 - x % 8)) & 1;
            found++;
        }
    }
    return found;
}

static std::string gDevice = "PalmV";
extern "C" void palm_set_device(const char* id) { gDevice = id; }

extern "C" int palm_boot(unsigned char* rom, unsigned long size) {
    EmROMReader reader(rom, size);
    if (!reader.Read()) { printf("palm: not a ROM image\n"); rom_free(); return 0; }
    EmDevice* device = new EmDevice(gDevice);
    if (!device->SupportsROM(reader)) { printf("palm: not a %s ROM\n", gDevice.c_str()); rom_free(); return 0; }
    // The session takes the buffer over; the ROM bank copies it.
#ifdef ESP_PLATFORM
    printf("palm: Initialize, PSRAM free %u largest %u, internal %u\n", heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM), heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    try {
#endif
    if (!gSession->Initialize(device, rom, size)) { printf("palm: Initialize failed\n"); return 0; }
#ifdef ESP_PLATFORM
    } catch (const std::bad_alloc&) {
        printf("palm: out of memory in Initialize: PSRAM free %u largest %u, internal %u\n",
               heap_caps_get_free_size(MALLOC_CAP_SPIRAM), heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
               heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        return 0;
    }
#endif
    // The session holds `rom` for SaveImage, never called here: it must not
    // free what may be the inside of the ROM bank's buffer.
    gSession->ForgetRomImage();
    if (!gRomAdopted) {
        printf("palm: the ROM bank made its own copy (small ROM offset not 0x%x)\n", (unsigned)ROM_SMALL);
        rom_free();
    }
    gRomReserve = nullptr;
    return 1;
}

extern "C" unsigned long palm_run(unsigned long cycles) { return gSession->RunEmulation((uint32)cycles); }
extern "C" unsigned long palm_clocks_per_second(void) { return gSession->GetClocksPerSecond(); }
extern "C" int palm_ui_ready(void) { return gSystemState.IsUIInitialized() ? 1 : 0; }
extern "C" int palm_power_on(void) { return gSession->IsPowerOn() ? 1 : 0; }
extern "C" unsigned long palm_os_version(void) { return gSystemState.OSVersion(); }

extern "C" void palm_pen(int down, int x, int y) {
    gSession->QueuePenEvent(down ? PenEvent::down(x, y) : PenEvent::up());
}

extern "C" void palm_button(int b, int down) {
    static const ButtonEvent::Button map[] = {
        ButtonEvent::Button::app1, ButtonEvent::Button::app2, ButtonEvent::Button::app3,
        ButtonEvent::Button::app4, ButtonEvent::Button::rockerUp, ButtonEvent::Button::rockerDown,
        ButtonEvent::Button::power};
    if (b < 0 || b > PALM_BTN_POWER) return;
    gSession->QueueButtonEvent(ButtonEvent(map[b], down ? ButtonEvent::Type::press : ButtonEvent::Type::release));
}

#include "EmPalmOS.h"
extern "C" int palm_pen_pending(void) {
    return EmPalmOS::PenEventsPending();
}

extern "C" void palm_key(unsigned ch) { gSession->QueueKeyboardEvent(KeyboardEvent((char)ch)); }

static Frame* gFrame;
static int gBpp;

extern "C" int palm_frame_bpp(void) { return gBpp; }

// CopyLCDFrame works out which lines changed from the core's dirty
// tracking, and MarkScreenClean() wipes it: copy first, then mark (the
// other order froze palm-emulator's Kindle on the boot logo).
extern "C" int palm_frame(uint8_t* out, int full, int* first, int* last) {
    if (!gFrame) gFrame = new Frame(320 * 480 * 4);
    if (!gSession->IsPowerOn()) {
        if (!full) return 0;
        memset(out, 0, PALM_LCD_W * PALM_LCD_H);
        *first = 0; *last = PALM_LCD_H - 1;
        return 1;
    }
    if (!EmHAL::CopyLCDFrame(*gFrame, full) || !gFrame->hasChanges) return 0;
    gSystemState.MarkScreenClean();
    Frame& f = *gFrame;
    gBpp = f.bpp;
    int y0 = full ? 0 : (int)f.firstDirtyLine, y1 = full ? (int)f.lines - 1 : (int)f.lastDirtyLine;
    if (y1 >= PALM_LCD_H) y1 = PALM_LCD_H - 1;
    const uint32 w = f.lineWidth < PALM_LCD_W ? f.lineWidth : PALM_LCD_W;
    const uint16 map2 = EmHAL::GetLCD2bitMapping();
    for (int y = y0; y <= y1; y++) {
        uint8* src = f.GetBuffer() + y * f.bytesPerLine;
        uint8_t* dst = out + y * PALM_LCD_W;
        if (f.bpp == 1) {
            Nibbler<1> n; n.reset(src, f.margin);
            for (uint32 x = 0; x < w; x++) dst[x] = n.nibble() ? 3 : 0;
        } else if (f.bpp == 2) {
            // The LCD controller's palette: each 2-bit value names one of
            // 16 shades (0 lightest). Four bands of four.
            Nibbler<2> n; n.reset(src, f.margin);
            for (uint32 x = 0; x < w; x++) dst[x] = ((map2 >> (4 * n.nibble())) & 0xf) * 4 / 16;
        } else if (f.bpp == 4) {
            Nibbler<4> n; n.reset(src, f.margin);
            for (uint32 x = 0; x < w; x++) dst[x] = n.nibble() * 4 / 16;
        } else return 0;
    }
    *first = y0; *last = y1;
    return 1;
}

extern "C" unsigned char* palm_memory(unsigned long* size) {
    *size = gSession->GetMemorySize();
    return gSession->GetMemoryPtr();
}

extern "C" const unsigned char* palm_savestate(unsigned long* size) {
    if (!gSession->Save()) { *size = 0; return nullptr; }
    auto& st = gSession->GetSavestate();
    *size = st.GetSize();
    return static_cast<const unsigned char*>(st.GetBuffer());
}

extern "C" int palm_restore(unsigned char* savestate, unsigned long size) {
    return gSession->Load(size, savestate) ? 1 : 0;
}

extern "C" int palm_install(const unsigned char* db, unsigned long size) {
    return (int)DbInstaller(size, const_cast<uint8*>(db)).Install();
}

#ifdef PALM_PROFILE
extern uint64_t gPalmProf[6];
extern uint64_t gPalmProfMem[2];
extern "C" void palm_profile(char* out, int n) {
    const double ins = gPalmProf[5] ? (double)gPalmProf[5] : 1;
    const double acc = gPalmProfMem[1] ? (double)gPalmProfMem[1] : 1;
    snprintf(out, n,
             "%.0fk instructions; host cycles per instruction: checks %.0f, fetch %.0f, opcode %.0f, "
             "cycle %.0f, special %.0f; memory %.0f (%.2f accesses of %.0f)",
             gPalmProf[5] / 1000.0, gPalmProf[0] / ins, gPalmProf[1] / ins, gPalmProf[2] / ins,
             gPalmProf[3] / ins, gPalmProf[4] / ins, gPalmProfMem[0] / ins, gPalmProfMem[1] / ins,
             gPalmProfMem[0] / acc);
    memset(gPalmProf, 0, sizeof gPalmProf);
    memset(gPalmProfMem, 0, sizeof gPalmProfMem);
}
#endif

#ifndef ESP_PLATFORM
#include "EmCPU.h"
// palmhost's `where`: the program counter, to see what a busy Palm is doing.
extern "C" unsigned long palm_pc(void) { return gCPU->GetPC(); }
#endif
