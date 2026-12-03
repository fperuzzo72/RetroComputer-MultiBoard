# CLAUDE.md

Context for Claude Code (or any assistant) picking up this project. Read
`README.md` first for user-facing details (build/flash/pairing/SD layout);
this file is about *why* things are built the way they are, and what's
still open.

## What this is

Emulator firmware for the Freenove FNK0103 3.5" ESP32 display board (the
"Cheap Yellow Display": plain ESP32-WROOM-32E, ST7796 SPI TFT, resistive
touch, microSD), with input from a BLE keyboard rather than the
touchscreen. PlatformIO + Arduino.

**Two machines are built from this tree**, one firmware each:

- `pio run -e msx` - MSX1, an Epcom Hotbit HB-8000. **Running on
  hardware**: boots a dumped BIOS into MSX-BASIC with no SD card, sound
  generated, BLE keyboard with US-International accents, cartridges from
  flash. 20-30 fps depending on scale.
- `pio run -e spectrum` - ZX Spectrum 48K. **Compiles; has never run.**
  There is no Spectrum ROM on this machine and the board was unplugged
  when it was written. Do not describe it as working.

The split that makes this possible: `src/boards/cyd/` is the board and
knows nothing about what is emulated, `src/msx/` and `src/spectrum/` are
machines and know nothing about the board, and `src/machine.h` is the only
thing that crosses. (Until 2026-09-28 the board lived in `src/device/` and
`src/main.cpp`; they moved, byte-identical builds, when a second board
arrived. See "The Paper Mono and the Macintosh" below.) `lib/z80/` is
the CPU, shared; `lib/fmsx_core/` is the rest of fMSX and is MSX-only,
excluded from the Spectrum build by `lib_ignore`.

## How it's built (context for future changes)

- **Emulator core** (`lib/fmsx_core/{Z80,fMSX,EMULib}`): vendored, not
  reimplemented, from Marat Fayzullin's fMSX via the `pebri86/esplay-fMSX`
  ESP32 port. Kept as close to upstream as possible - changes are
  localized and commented (search `MSX.c` for "embedded fallback" to find
  the one deliberate patch, which adds a C-BIOS fallback to `LoadROM()`).
  Do not casually "clean up" this code; it's old, terse C on purpose and
  matching upstream matters more than style here.
- **Video** (`lib/fmsx_core/video/AVideo.i` + `msx_display.h` +
  `src/display_bridge.cpp`): AVideo.i is also vendored (from the same
  esplay-fMSX project, MIT-licensed portion by Schuemi), trimmed to
  remove a touch-driven virtual keyboard overlay, and rewritten to render
  one 24-line band at a time instead of keeping a whole frame (see
  docs/MEMORY.md for why). `display_bridge.cpp` is the one file that talks
  to TFT_eSPI, and it owns where the picture lands and at what scale.
  **An earlier note here claimed TFT_eSPI wants normal RGB565 order and
  that the byte swap was dropped. That was wrong and it cost hours**:
  `pushPixels` streams the buffer raw and needs `setSwapBytes(true)`. See
  docs/DISPLAY.md, which collects that and the other two display faults.
- **Keyboard**: split in two on purpose. `src/ble_keyboard.cpp` is only
  transport (NimBLE central, Boot Keyboard Input Report 0x2A22, falling
  back to generic Report 0x2A4D). Everything about what the keys *mean* -
  the US-International layer, the dead keys, this machine's matrix - is in
  `src/msx_keys.c`, which is plain C and knows nothing about BLE. The
  Hotbit's matrix does not match the international MSX layout fMSX
  assumes, so `Keys[]` goes unused and the matrix is rebuilt from scratch
  every frame. **Read docs/KEYBOARD.md before touching any of it**; the
  layout came out of the BIOS ROM's own tables and the dead keys were
  identified on the hardware.
- **The C/C++ wall** (`src/msx_bridge.h`): fMSX's `Z80.h` does
  `typedef unsigned short word` and the ESP32 Arduino core's `Arduino.h`
  does `typedef unsigned int word`. Any translation unit pulling in both
  fails to compile, and letting Arduino's 32-bit `word` win would silently
  change the layout of every fMSX structure. So **no .cpp file may include
  MSX.h or Z80.h** - C++ talks to the core only through `msx_bridge.h`,
  and the implementations live in plain-C files that never see Arduino.h.
- **Memory**: the single hardest constraint, and the reason for several
  things that look odd (the BIOS executing from flash, the video band
  buffer, EmptyRAM being a static array, the allocation ordering in
  `setup()`). **docs/MEMORY.md has the measured numbers**; do not undo any
  of it without reading that first.
- **Serial console** (`src/debug_console.cpp`): types into the emulated
  machine and reads its screen back, so the firmware can be verified over
  the USB cable with nobody watching the panel. This is how the keyboard
  layout was worked out and how it should be re-checked after changes.
- **BIOS**: the owner's own dumped Hotbit HB-8000 BIOS, embedded in flash
  by `tools/embed_rom.py` into `src/hotbit_bios_data.c`. **That file and
  the ROM it comes from are gitignored and must never be committed or
  published.** A clone without them still builds: `tools/local_bios.py`
  (a PlatformIO pre-build hook) only defines `HAVE_LOCAL_BIOS` when the
  generated file is present, and otherwise the C-BIOS in `src/cbios_data.c`
  is used - which boots cartridges but not MSX-BASIC. An `MSX.ROM` on an
  SD card still overrides both.
- **SD card** (`src/sd_mount.cpp`): via ESP-IDF's
  `esp_vfs_fat_sdspi_mount` (not Arduino's `SD.h`) so the vendored core's
  plain `fopen()`/`fread()` on hardcoded `/sdcard/msx/...` paths work
  unmodified. **Not mounted at boot** - see open item 3. Two things here
  are load-bearing: the host must be set to `SPI3_HOST` explicitly,
  because the default is the display's bus and taking it blanks the panel
  with no error at all, and `max_files` must stay small, because FATFS
  keeps a 4kB cache per open file.
- **CI** (`.github/workflows/build.yml`): builds the `fnk0103` PlatformIO
  env on every push/PR and uploads `firmware.bin` +
  `bootloader.bin`/`partitions.bin` as an artifact, so a full ESP32
  toolchain is never required locally - flash the artifact with `esptool`
  alone. This exists because this project's firmware was never actually
  compiled in the sandbox that originally wrote it (no toolchain
  download there) - GitHub Actions is the first real compile pass, so
  treat early CI failures as genuinely new information, not noise.

## Known open items / likely next requests

1. **Speed.** Largely solved, and not where anyone was looking.

   **Measure before touching this**: `q` on the serial console splits a
   frame into its parts on both machines. The emulated Z80 runs at 9.1MHz,
   260% of a real Spectrum, and never was the bottleneck. What was: a
   `getTouch()` call once per frame, costing **12.6ms of a 23ms frame**,
   because TFT_eSPI debounces pressure in a loop with a `delay(1)` in it
   and an untouched resistive panel is noisy. The hold gesture now reads
   `getTouchRawZ()` instead, at 45us. Spectrum went 43 -> 98 fps, MSX
   15.3 -> 21.8 at 1.5x and 31.7 at 1:1.

   What is left is the panel. The MSX blit is 13ms at 1:1 against 9.8ms of
   unavoidable wire time (786kbit at 80MHz). **At 1.5x, 60fps is
   arithmetically impossible on this bus**: 110,592 pixels 60 times a
   second is 106Mbit/s and the bus carries 80.

   **Two things past this were tried and measured slower. Do not redo
   them without reading this.**

   - *DMA per scanline*, two line buffers and `pushPixelsDMA`: blit
     13.3ms -> 20ms. A line is 512-768 bytes and TFT_eSPI's per-transfer
     setup costs more than the conversion it overlaps. (An earlier attempt
     also put a flashing white screen up. That was a buffer-reuse bug; the
     slowness is real and survives fixing it.)
   - *The blit on its own task*, pinned to core 0, with two 12-line bands
     costing the same RAM as one 24-line band: 31.7 fps -> 26.8, and the
     blit itself 13.2ms -> 32.1ms. Two cores running flat out contend for
     flash cache and DRAM by more than the overlap wins, and the MSX was
     left with 300 bytes of heap. The deadlock it started with is worth
     remembering too: draining the queue by taking every band permit can
     never succeed, because the renderer always holds one.

   What did work: pushing `BLIT_ROWS` rows per `pushPixels` call rather
   than one. Two is the sweet spot - four gains 0.4 fps more and costs 2kB
   that the BLE keyboard needs.

   **And then `-D FMSX`, which was the real one.** `lib/z80/Z80.c` has a
   fast inline `OpZ80` for fMSX that reads the `RAM[]` page table directly
   instead of calling `RdZ80` for every instruction byte, and this project
   had never defined the flag that enables it. MSX-BASIC at 1:1 went from
   28.4 to 36.6 fps, the Z80's share of a frame from 15.2ms to 10.9ms.
   The Spectrum's copy of the core opts out in `z80_names.h`: it has no
   `RAM[]` and must not link against fMSX's.

   **Measure on a fixed workload.** How long a frame takes depends on what
   the emulated program executes, not only on its T-states - Nemesis reads
   30 to 42 fps depending on whether it is on its title screen or running
   its attract mode, and comparing across those is how a change gets
   credited with a win it did not earn. MSX-BASIC at its prompt is the
   bench used here.

   Two more things tried after that, both dead:

   - *The Z80 loop in IRAM* (`-D Z80_IN_IRAM`, an attribute on RunZ80):
     the linker comes out **5752 bytes over**. The loop is too big.
   - *BLE scanning as a suspect*: turning the scan off changes nothing,
     measured. It is not stealing time from the emulation.

   Where the MSX time still goes, per frame at 1:1: blit 13.0ms against
   9.8ms of unavoidable wire, Z80 10.9ms, everything else about 3.4ms.
   Both machines' Z80 copies now run at about the same rate, so the core
   itself is not the outlier it was.
2. **Nobody has heard the sound.** `InitSound()` reports 22050Hz,
   `PlayAllSound()` feeds `RenderAndPlayAudio()` into the I2S built-in DAC
   (`src/audio_glue.c`), and `PLAY` runs without stalling the frame rate,
   but no sound has been confirmed coming out of the speaker. Freenove's
   own MP3 example for this board uses `AudioOutputI2S(0, 1)`, the
   internal-DAC mode, which is what that file drives.
3. **The SD card is not mounted at boot** (see the note in `setup()`).
   Nothing needs it - the BIOS is in flash - and mounting costs ~45kB,
   which with a card in the slot left the emulated VRAM 12 bytes short of
   fitting. `m 1` on the serial console mounts it on demand. Loading ROMs
   and anything MSX-DOS-shaped will have to mount it and decide what to
   give up for the memory; that is the next real design question here.
4. **No cartridge loading yet.** `ROMName[0]` still points at a fixed
   `/sdcard/msx/games/game.rom`. A ROM browser is the natural next step
   and needs item 3 settled first.
5. **No floppy, no MSX-DOS.** Would need a DISK.ROM and the card mounted
   for the life of the session.
6. **No joystick emulation** - `Joystick()`/`Mouse()` in
   `src/platform_glue.c` return 0 unconditionally. Cursor-key-as-joystick
   games still work via the keyboard.
7. **PSRAM**: settled, there is none. `esptool flash-id` reports an
   ESP32-D0WD-V3 with no embedded PSRAM and 4MB of flash. The whole memory
   budget in docs/MEMORY.md is built on that.

## The Spectrum tape: two mechanisms, and why both are needed

`src/spectrum/spectrum_tape.c` plays a `.tap` **as a signal** - bit 6 of
port 0xFE driven from a generated pulse train, standard timings - and also
**traps the ROM's LD-BYTES at 0x0556** and hands over whole blocks when the
tape is sitting at the start of one. Neither alone is enough:

- The trap is instant but only serves loaders that call the ROM. Nebulus
  brought its own and stopped at block 4 forever.
- The signal serves any loader, correctly, but at tape speed - and tape
  speed is real: Halls of the Things is 148 seconds of tape and Nebulus
  273, measured off the `.tap`. This board runs the Z80 at about 0.9 of a
  real Spectrum, so a signal-only load of Nebulus is five minutes with a
  blank screen. **That looks exactly like a hang and is not one**; it cost
  a day here before `spectrum_tape_progress()` existed to tell them apart.

So the trap takes the blocks the ROM asks for and the signal takes the
rest. The trap is disarmed for good the moment a loader is caught reading
mid-block, because from then on it is in charge.

The trap plants an opcode, which needs the ROM in RAM: `spectrum.c` copies
it there at startup (16kB) and `spectrum_rom_writable()` hands the copy
over. Without the copy everything still works, only slowly. The copy is
also about 7% faster than executing from flash, which was measured and is
not why it is there.

**The trap returns what LD-BYTES returns** (A = the XOR of every byte it
read, carry if that is 0), because loaders look. Elite asks for three
bytes short of its block and goes on only if A comes back 0xDC, the
unread tail's checksum; before 2026-09-30 the trap left A alone and Elite
asked again forever, and its snapshot was a loop under the loading
screen. It now stops at its Lenslok screen, which needs the lens that
came in the box. `FORCE=1 load` snapshots a game the heuristics doubt.

### tools/tapebench - test this without the board

The whole thing compiles on the host against the real `spectrum_tape.c`,
the real `lib/z80`, and a real ROM. It runs a three-minute tape in under a
second, which is the only reason any of this got debugged.

```bash
make -C tools/tapebench
./tools/tapebench/loader 48.rom game.tap   # will the ROM loader accept the signal
./tools/tapebench/load   48.rom game.tap   # boot, type LOAD "", does the game come up
TRAP=0 ./tools/tapebench/load 48.rom game.tap   # signal only, no shortcut
```

Measured over the 30 tapes: **28 load with both mechanisms, 26 with the
signal alone.** Avalon and Thrust load with neither. Run this before
believing anything about tape changes - reasoning about pulse timings on
the device is how a week disappears.

### Which is why the firmware ships snapshots, not tapes

`tools/tapes_to_snaps.sh` runs that same bench over a directory of tapes,
snapshots each game once it has loaded, and verifies the snapshot by
restoring it into a fresh machine. The firmware carries the results: 28
snapshots, plus the two tapes that would not convert. **Do not build a
game in twice** - a tape and a snapshot of the same game is a megabyte of
flash for nothing, and flash is 84% full.

The tape code stays because the conversion needs it, because Avalon and
Thrust still ride on it, and because it is the only honest way to load a
tape a user supplies later.

## The e-ink boards: Paper Mono and PaperS3 (2026-09-29)

`src/boards/eink/` serves both M5Stack devices; `eink_board.h` is the only
place they differ (panel size, turned round or not, buttons or not, the
buzzer's pin). `pio run -e papers3` builds for the PaperS3: 960x540
ED047TC1 through freeink-sdk's BoardPaperS3 and M5GFX 0.2.26, GT911 touch,
the PaperS3 MicroBASIC's memory settings. No readable buttons, so a finger
held 1.5s is a full refresh and 5s a restart into the boot menu, on both
boards.

**The PaperS3 carries three firmwares since 2026-09-30**: CrossPoint in
app0 (6MB), MicroBASIC in app1 (2.5MB), this in **app2 at 0x8A0000**
(7.3MB). `partitions-papers3.csv` is byte-identical below its header to
crosspoint-reader-m5papers3's and MicroWriter-BASIC-PaperS3's; the
migration's backup and images are in `~/github/_backups/papers3-2026-09-30/`.
The boot menu offers every other app slot that holds a firmware
(`ota_slots.cpp`), named from NVS `ota_names` (CrossPoint and MicroBASIC
write theirs; this writes "RetroComputer", which is how CrossPoint's Home
lists it), and switches by writing otadata by hand with `(seq - 1) % <OTA
slot count>`: esp_ota_set_boot_partition() refuses on the PaperS3, and
the two siblings used to assume two slots. **First boot on the PaperS3
2026-09-30**: touch found on the first try, card mounted, the boot menu
timed out into the MSX. Panel orientation and where taps land are still
to be checked by eye. PlatformIO's "Checking size" there measures against
app0's 6MB, not app2's slot.

**Sound on the e-ink boards is the buzzer.** The Spectrum hands its
speaker bit's flips by T-state to `beeper.h` (`src/boards/eink/beeper.c`,
RMT on EINK_BEEPER_PIN), which is its real sound. The MSX plays **fMSX's
full mix as PCM** (`src/boards/eink/audio.c`), the technique of PaperBoy,
the PaperS3 Game Boy emulator: LEDC PWM at 32768Hz whose 10-bit duty
follows the sample, an overflow interrupt taking one sample a period, and
a task of its own keeping the ring filled through RenderAndPlayAudio(), so
the sound does not stutter when the emulation is late (AUDIO_PULLS makes
PlayAllSound() a no-op). The owner found it far better than the first
version, which `snd voz` on the console still selects: the loudest PSG
voice as a square wave (`msx_beeper.c`). `snd off` is silence.
**The PCM's centre follows the sound's level, not a fixed 50% duty**
(2026-10-01). With the PaperS3's direct-drive panel scanning, the owner
heard a hiss. Found by ear, step by step: the ring never ran dry (`snd`);
muted, silence (`snd mudo`); with the panel paused, gone (`fe s`); held at
a fixed duty with no sound, it hissed at 50% and hardly at 10% (`snd dc
N`). So the panel's current ripples the supply and the buzzer turns it
into noise in proportion to its own mean current. Now the centre rises
with 2ms of lookahead and falls over ~60ms: silence draws nothing, a quiet
passage about a sixth of what it did, peaks the same (host test, no
clipping). The owner: "o chiado praticamente sumiu".

**The PaperS3 drives its panel directly** (`pio run -e papers3`,
`src/boards/eink/fastepd.c`, after PaperBoy's Modos Smooth Graphics, MIT,
`third_party_licenses/paperboy_msg.txt`): no M5GFX, no waveform; the ESP32
clocks the ED047TC1 itself through the LCD peripheral and pushes a changed
pixel for four scans. **First run on the device 2026-09-30: the owner found
it "excelente, mais rápido do que no MSX de verdade"**, the right way round
with no flips. Measured then: an empty scan of 540 rows takes 24ms (~45us a
row against ~11us of bus time), so there is room to go faster. The i80 bus
refuses DC -1 and takes PaperBoy's GPIO49 (not a pin on the S3). **The
default `papers3` build since 2026-10-01**, after the owner found the Mac
("sensacional, mouse fluindo"), the menus and the Spectrum good on it;
`papers3-waveform` keeps the M5GFX way. README "e-ink: variants and
options" lists every build, console option and the commit of each step.
`fe` on the console reports scans and flips the axes.

**The MSX runs at 50Hz by default since 2026-09-30** (`msx_hz()` in
msx_bridge.c, `hz 50|60` on the console, NVS). The Hotbit itself is 60Hz
(TMS9128, NTSC timing under PAL-M colour; this BIOS says 60 at 0x002B),
and cartridges time themselves by the VDP interrupt, so at 60 H.E.R.O. and
The Goonies run a fifth faster than at 50. Measured: 58.8fps at 60Hz,
50.00 at 50Hz. **The owner's own Hotbit played them at 50**: he found 60
too fast and 50 "perfeito, como lembro", and says the real one he had ran
like this. The sources found (msx.org) describe the HB-8000's VDP as 60Hz
PAL-M, and this BIOS dump says 60; how his ran at 50 is not settled, and
his memory of the machine outranks a forum post.

**Action games are not playable on the Paper Mono** (2026-10-01, the
owner's verdict after The Goonies at 100% and 50% speed, frequent cleans,
and the 53a5de8 build from before the sound and speed work: "bem ruim"
every time). Its waveform refresh is ~400ms and cannot be bypassed. It
stays current as a curiosity: BASIC, slow games, music, the Mac. `vel`
(MSX speed, NVS) and the cap in `c AFTER MS CAP` came out of that test.

**The MSX draws one frame in five on e-ink** (DISPLAY_FRAME_PERCENT, fMSX's
UPeriod). Drawing a frame cost 19ms of a 16.7ms frame on the PaperS3, the
MSX ran at 32fps and its music slowed with it; at 20% it makes 60fps, and
twelve pictures a second is still several for every panel refresh.
`t x y` on the console taps a menu (in `d`'s pixels), so the selector can
be driven with nobody at the board.

## The Commodore 64 (2026-10-01)

`lib/c64/` is retroelec's T-HMI-C64 at dea1a82, **GPLv3**, vendored with
the owner's consent to what that does to the licence (see LICENSE). Every
local change says `NOT UPSTREAM` and is listed in `lib/c64/README.md`;
`src/c64/` holds this project's drivers, chosen by `BOARD_RETRO` in its
Config.h. Runs on the PaperS3 (BASIC, sound, keyboard, cartridges);
`tools/c64host` runs it on the Mac with PNGs. **Use c64host first.**

Things that cost time and are not obvious from the code:

- **The KERNAL needs three bytes patched** ($EE13, $ED40, $EDCC: SEI to
  BRK) for the core's 1541 hooks; unpatched, every LOAD says ?DEVICE NOT
  PRESENT. Found by diffing against upstream's embedded KERNAL: only those
  three differ. `tools/make_c64_roms.py` does it.
- **ATN cannot be read from $DD00** in this core (always $97), so the
  IECOUT hook tells data from commands by the return address on the stack
  ($ED1B or $EDE9 means data). That is how SAVE works.
- **The C64 must yield once a frame** (`waitMS(1)` at raster line 311).
  Busy-wait pacing starved the Arduino setup task on core 1 and BLE never
  started: the keyboard did not connect inside the C64.
- **PlatformManager::initialize() before anything** in lib/c64, and the
  SID's playAudio gets its size in bytes, not samples.
- `Floppy.h` was renamed `C64Floppy.h`: fMSX has one too, and the disk is
  case-insensitive.
- **Cartridges**: types 0, 5 (Ocean) and 19 (Magic Desk). OneLoad64's
  root-level .crt files are all type 19, so its whole collection should
  work; ten were checked on the host. EasyFlash is not implemented and
  has not been needed. Fast loaders that run code in the drive (Maniac
  Mansion) cannot work: the 1541 is emulated at the KERNAL's level.
- **`put` on the console** writes to the card through the USB cable
  (tools/sd_put.py). Each 2kB block is acknowledged with '+', because
  without it the RX buffer overflowed and big files came out corrupt, and
  the board waits with vTaskDelay, because spinning on readBytes tripped
  the task watchdog.

## The PC, MS-DOS in text mode (2026-10-01)

`lib/pc8086/` is M5PaperDOS's 8086 core (MIT, after 8086tiny), from the
owner's fork ~/github/M5Paper_8086; `src/pc/` is the glue; `tools/pchost`
runs it on the Mac in real time and prints the screen. **Use pchost
first**, with `PCLOG=1` or `2` for the core's own logs (build without
`PC8086_LEAN` to get its per-instruction trace back).

- **The core's headers stay off the include path** (memory.h, video.h,
  disk.h would shadow others): library.json points includeDir at an
  empty folder and src/pc/pc8086.h includes them by relative path.
- **Speed was the tracing, not the emulation.** 352k instructions/s at
  first; the profile (`s` on the console) showed 99% in the CPU. The
  trace ring, CPU context and IVT watch per instruction, now under
  `PC8086_LEAN`: 562k. `-O2` for the library (Arduino builds -Os): 588k,
  746k in a tight loop. Tried and measured useless: the dispatcher in
  IRAM (+1%, and internal heap fell to 9kB, BLE needs it), byte-wise
  operand fetch instead of unaligned 16-bit loads (no change). About 2x
  an IBM XT, enough for DOS and WordStar.
- **INT 16h/00 must wait.** Upstream returned AX=0 with no key; WordStar 3
  calls 00 without checking 01 first and typed garbage. Now the INT runs
  again until a key arrives (bios.c, NOT UPSTREAM).
- The BIOS is high-level: INT 10h/13h/16h are C (bios.c), intercepted at
  the `CD xx` opcode, so a program that hooks one of them is bypassed.
  Not seen to matter yet.
- **WordStar on /msdos.img opens documents on A:**: its WS.COM returns
  drive 1 at offset 1E1Dh (`mov al,1`). Found by watching the FCB's drive
  byte. That is the install, not the emulator. Byte 1E1Eh set to 0 on
  the card on 2026-10-01 with the owner's OK, through DEBUG in the PC.
- **AF was never set by arithmetic** (upstream): DAA then used a stale AF
  and DEBUG printed hex wrong ("H<<=" for "B001"). Now set in 47 places.
  If digits or BCD come out odd in a program, think flags first.
- The image's AUTOEXEC.BAT and CONFIG.SYS have Unix line endings, which
  is why DOS echoes them in a staircase at boot.
- Graphics (CGA, mode 13h) are not drawn: pc_text.c says so on screen.
- **lib/pc8086's font has only 0x00-0x7F** and 12 line pieces above;
  everything else drew blank (Volkov Commander's frames). The real one is
  code page 437 from the owner's EGA.CPI (tools/make_pc_font.py,
  HAVE_PC_FONT, gitignored like the ROMs).
- **Floppy images** (tools/make_pc_floppy.py): the DOS boot sector wants
  IO.SYS and MSDOS.SYS as the first two root entries. `mformat -v` puts
  the label first, and mtools writes VFAT entries in front even with
  MTOOLS_NO_VFAT; both gave "Non-System disk". The script strips them.
- Paper Mono: 455k instructions/s against the PaperS3's 587k, not looked
  into.
- **The Mac has a clock chip now** (lib/umac/src/rtc.c, not upstream):
  umac ignored it and the Mac said 1904. Its parameter RAM is kept in NVS
  ("macpram"). machost reads the Time global (0x20C) to check it; on the
  board `hora` prints it. Verified 2026-10-03 on the PaperS3, two seconds
  from the board's clock.
- **The clock** (clock.cpp): the RTC holds **UTC** (CrossPoint sets it;
  measured three hours ahead of the Mac in Brasilia), the system TZ is
  `<-03>3`, the PC's BIOS reads localtime(). DOS takes its *date* from
  INT 1Ah 04h but its *time* from the BDA tick count, which is why the
  ticks now start at the time of day. Read before the input task starts:
  the RTC shares the touch panel's bus; the console's `rtc` takes i2c_lock.
- **The internal heap leak was BLE, not the panel or the PC** (found
  2026-10-03). NimBLE kept every advertising device its scan heard, and
  the e-ink boards scan for as long as no keyboard is connected: after 80
  minutes of Volkov Commander's screen saver the Paper Mono had 28 bytes
  left, the PC's loop stopped and touch did nothing. The screen saver was
  a coincidence; the time was what mattered, and a run with a keyboard
  connected (scan stopped) looked clean, which sent the hunt after the
  panel first. Proven: with `scan->setMaxResults(0)` the heap held at
  20.7-20.9kB for 8 minutes while 150 adverts came in; before, it fell
  all the time. The same fix made the CYD's keyboard pair at all.
## The Android board (2026-10-21)

`src/boards/android/` + `android/`: all five machines as one Android app
for the Boox Tab Mini C (colour) and the HiBreak Pro, modelled on the
Android CrossPoint (`~/github/crosspoint-reader-android`, which runs on
both). **All five ran on the Mini C on 2026-10-21** (adb found it after
`adb kill-server`); the HiBreak Pro is untried. `tools/androidhost` runs the same board on the Mac: use it
first, as machost/pchost/c64host for the cores.

- **retro_board.c is plain C**, no Android: picture (RGB565, up to
  640x400, a sequence number that moves only on a real change), keys as
  boot reports (the machines do their own layout), the selector as a pause
  until the app's menu answers, display_mono.h for the Mac and the PC, the
  trackpad. android_jni.cpp is the only C++; it must not include MSX.h or
  Z80.h (the C/C++ wall), and it routes stdout/stderr into logcat.
- **shim/** is real-time ESP-IDF (not tools/hostshim's simulated clock),
  and NVS is one file per key in the app's files dir, so choices persist.
- **Lessons carried over from the Android CrossPoint**: the machine thread
  gets an 8MB stack (bionic's 1MB default crashes in moving places); the
  Surface is asked for at its own size (any other size is resampled, and a
  resampled pixel picture is a blurred one); the window, not
  displayMetrics, gives the size; surfaceDestroyed is synchronous under the
  same lock as a post; All files access for a visible folder.
- **What the NDK added**: EMULib reads ANDROID as its author's own Android
  port (LibAndroid.h): `-UANDROID` for the C. In a shared library every
  global is exported, so an unused GetColor() in video_glue.c kept an
  undefined VideoImg alive: hidden visibility plus --gc-sections.
- lib/c64 builds as its own static library (PLATFORM_LINUX, pthreads),
  so its generic header names stay off the others' include path.
  c64_machine.cpp and pc_machine.cpp list their folders through POSIX off
  an Arduino board (C64_ROOT, PC_ROOT = the card folder).
- The Mac never polls its selector: another disc restarts the app into it.
  The C64 restarts for another entry too (as on the boards).
- **The selector answers from the UI thread.** selector_active() stays
  true until the machine has taken the choice: clearing it with the
  answer let the MSX's loop leave between selector_frame() and
  selector_active(), and a game chosen in the menu never loaded.
- Seen on the Mini C: colour, the paired keyboard reaching nativeKey (the
  IME is not in the way), AAudio at the asked rate (22050 MSX, 32750 C64),
  games switching. Not measured yet: the 50Hz pacing, the Boox refresh
  modes, sound quality.
- **Boox "freeze apps"** disables the package (enabled=3; `am start` says
  the Activity does not exist): `adb shell pm enable
  org.retrocomputer.multiboard`. Its screencap prefixes a text line to the
  PNG; cut at `\x89PNG`.
- `adb input text` presses and releases faster than the MSX scans: lost
  and doubled letters there are the test, not the keyboard.

- **Games from the card on Android** (2026-10-25,
  `src/boards/android/card_catalogue.c`). The built-in cartridges,
  snapshots and tapes were for the ESP32 boards, so a game started with no
  card in the slot; on Android, under RETRO_BOARD_ANDROID, msx_carts.c,
  spectrum_snap.c and spectrum_tapes.c list the card's msx/ (.rom .mx1
  .ri) and spectrum/ (.sna .tap) instead, in alphabetical order, the
  choice kept by file name (msxcartname, specsnapname, spectapename). The
  MSX loads the file by its path through fMSX's own loader (mirroring,
  MAP_GUESS), not "flash:cart"; a snapshot must be a 48K .sna. The C64's
  folder listing had a cap of 64 and no order: off the boards, 8192 and
  alphabetical. On the Mini C since then: 609 MSX1 games (the No-Intro
  set), the 30 Spectrum ones, 2397 C64 (OneLoad64's root plus the
  romset), 189 Amiga. androidhost builds with RETRO_BOARD_ANDROID and
  takes RETRO_CARD.

## The PC 386 on Android: DOSBox Pure (2026-10-21)

`src/pc386/pc386_machine.c` + `lib/dosbox-pure` (codeberg.org/schelling,
468dad0; GitHub only says it moved). A sixth machine, Android only, last
in machine_list so the others' NVS indices stay. **Ran on the Mini C**:
ELITE+ (MCGA), GP2's SVGA menu, Windows from the iDOS DOS.zip with the
mouse. Use `tools/dosboxhost` first.

- **dlopen, not linked in**: libdosbox_pure.so is its own CMake target;
  its globals (mem_readb, CPU_*, PIC_*) would meet lib/pc8086's and the
  others'. Its retro_* are exported by RETRO_API despite hidden
  visibility.
- **The core keeps time by the wall clock** (time_cb): its start menu
  ignores keys for 200ms after opening, so a host that runs frames flat
  out never gets a key through. dosboxhost runs in real time.
- **The recompiler on Apple Silicon** fails to mprotect its cache ("Setting
  execute permission on the code cache has failed") and dies with SIGILL
  once 32-bit code runs (GP2). Android allows it. On the Mac, set
  `dosbox_pure_cpu_core=normal`.
- **Colour**: XRGB8888 to RGB565 rounded, not cut. Cut, the menu's
  blue-grey (25,29,31) became a faintly green grey and the Boox's colour
  boost made it plain dark green. The Boox boosts saturation of
  everything; screenshots show it.
- Core busy on the Mini C: 8% for a minute of menu and ELITE's protection
  screen, 16% on GP2's menu. Not measured in play yet.
- **Boox auto-freeze** is on for the app (logcat `isAutoFreeze:true`):
  after an install or force-stop it comes back disabled. `adb shell pm
  enable org.retrocomputer.multiboard`.
- **Accents**: DOS's own US-International, FreeDOS's `ux` built into
  DOSBox, on codepage 850 (`ux 850`, a NOT UPSTREAM change so the option
  takes a codepage; 860 is not built in). The country table is Brazil's.
  Seen on the Mini C: é á ã õ ç ê, DATE 21/10/2026.
- **4:3** (display_set_four3): a whole scale across, rows to 4:3 down;
  touch maps through view_sx/view_sy. **Right button**: a second finger
  while the first is down (nativeTouchSecond).
- **Function keys**: the Boox takes F3-F11 itself, before dispatch
  (measured with `input keyevent KEYCODE_Fn` and the app in front: F5
  screenshot, F8 home, others SystemUI; F1/F2 pass), and swallows the
  digits of Meta+digit (the Meta key arrives, the digit never does).
  Ctrl+Alt+digit passes whole: RetroActivity.functionKey() makes it
  F1-F12, letting Ctrl and Alt go in the machine first. The owner's
  keyboard is a Logitech MX Mechanical Mini; it sends real F1-F12 (HID
  0x3A-0x45), the Fn is inside it. `sendevent` to the keyboard's node is
  refused by SELinux: combinations can only be tested by hand.
- **GP2 in play** (log kept, 2026-10-21): core busy 32% loading, 63% in
  the menus and the start, 82% the minute of racing. Protected mode: auto
  cycles give it all the CPU they can, so 82% is the Mini C near its
  ceiling, not overload. The owner finds the speed very good; a
  Pentium-era game would feel it. In Windows the core reads 43-79%, the
  same auto cycles filling idle time.
- **Key repeat** (keyboard.cpp, NOT UPSTREAM): the last key still held
  repeats again when the repeating one is let go. Fixed Test Drive (Up
  held, A for gears); GP2's keys stayed good.
- **One disk with everything** (tools/make_dos_hd.py): the GP2 disk plus
  the boards' msdos.img and the iDOS DOS.zip, for the PC 386; msdos.img
  plus TP and TCPP for the 8086 PC. Same CONFIG/AUTOEXEC/PATH, C:\BAT
  launchers, AJUDA. **The 8086 PC does not boot the 256MB GP2 disk**, not
  even untouched: after 40 sectors of COMMAND.COM it runs into garbage
  (PCLOG: ENTERs at E8C3:74E2). The 31MB one boots. Not looked into.
  DOSBox Pure runs AUTOEXEC.BAT through AUTOBOOT.DBP; it must end with
  %COMSPEC%, as a bare COMMAND finds MS-DOS's and says "Incorrect DOS
  version", and with nothing DOSBox Pure goes back to its menu.
- **Right button: open.** The second finger reaches the board (logcat
  "touch: right button down/up", ~80ms apart in a quick tap), but Volkov
  Commander marked nothing. Next: whether "pc386: the core read the right
  button" appears (the core's binds do include MOUSE_RIGHT), tested on
  DOSBox Pure's start menu, where a right click is cancel.
- **Test Drive in play** (EGA, 2026-10-21, log kept): core busy 4% of a
  minute of driving, 9% for the minute with the menu and its start.
  DOSBox's auto cycles give a real-mode game a fixed old-PC speed, so this
  is what the game asks, not the room left.

## The Amiga on Android: PUAE (2026-10-25)

`src/amiga/amiga_machine.c`, a table for `src/libretro/lr_frontend.c`,
which the PC 386 moved onto the same day (`pc386_machine.c` is a table
too now; LR_MACHINE() makes the Machine). Seventh in machine_list.
PUAE is `third_party/libretro-uae` at 7387937 and CAPSImg
`third_party/capsimg` at ed4cb09, **submodules, not vendored**: 41MB of C
compiles, mostly the generated 68000 core. **Ran on the Mini C**:
Turrican from the IPF in the owner's romset, KS 1.3, 59.83fps (an NTSC
model for a USA disk), core busy 50% at the title (75% loading); 21-23% on
the Mac.

- **The sources come from PUAE's Makefile.common**
  (`tools/libretro_sources.py` -> `puae_sources.cmake`), with jni/Android.mk's
  defines. GIT_VERSION is set in CMake: the generated one has a space.
- **IPF needs CAPSImg, by dlopen("capsimg.so")**. An APK carries only
  lib*.so, so CMake compiles a copy of caps.c asking for libcapsimg.so;
  the submodule is untouched. CAPSImg's configure only answers
  HAVE_STRUCT_DIRENT_D_TYPE: `android/app/src/main/cpp/capsimg/config.h`.
  On the Mac, PUAE looks in the system dir: build CAPSImg there as
  capsimg.so (the c++ line is the CMake list).
- **The owner's Kickstarts** are in iCloud's RetroArch System folder under
  PUAE's names (kick34005.A500 is the right 1.3, MD5 82a21c18...). They go
  to the card's amiga/system, never into the repo. Without kick34005.A500
  the option says AROS.
- **The romset is IPF** (commodore-amiga-romset-us.zip in iCloud's
  "01 Arquivos/Emuladores": a zip of zips, 197 games). PUAE opens the
  inner zips and unpacks to saves/TEMP.
- **Keyboard joystick** (lr_frontend, kbjoy): on from the start, RetroPad
  0, arrows and Ctrl; F10 off, F9 RetroPad 1. **PUAE reads no joystick
  until retro_set_controller_port_device()** says a RetroPad is plugged in
  (retro_devices[] starts at NONE); every frontend calls it after loading,
  this one did not, and Turrican's fire did nothing on either port.
  dosboxhost (DBP_PAD=1, {+!}/{-!}, DBP_FIREPORT) showed fire starting the
  game on port 0 and 1 alike, nothing without. Fire works on the Mini C.
- **Keys, settled 2026-10-25:** "one key held blocks the others" was
  Turrican itself: fire held is its lightning beam, swung with the hero
  standing still; tapping fire shoots while running. The log (lr_hid
  prints the joystick as U/D/L/R and fire on each change) showed arrow and
  Ctrl arriving together. The owner confirmed on the Mini C, cropped
  picture included. Speedball 2 runs.
- No floppy drive noise: puae_floppy_sound=100, which is PUAE's
  "disabled" (the value is how much the volume is cut). Owner's choice.
- **The frontend answers with the core's declared defaults** (2026-10-25).
  A core declares its options (SET_VARIABLES: "Label; default|other|...")
  and may count on hearing the default back; lr_frontend answered NULL for
  every option it did not set. DOSBox Pure falls back to its own defaults,
  PUAE does not fully: the crops were wrong without them (they need
  puae_crop_mode=both). PUAE declares 112; dosboxhost prints them with
  DBP_DEBUG=1 and DBP_NODEFAULTS=1 answers NULL as before.
- **Framing**: PUAE gives 720x574 with the PAL overscan, a game off to the
  right with its right edge cut (seen on the Mini C). With the defaults,
  puae_crop=minimum gives a steady 716x240 for Turrican in play, centred,
  the whole status bar, a thin border; "auto" fits closer but changes size
  with each screen, which at 4:3 changes the scale. minimum it is.
- PUAE's default puae_mapper_mouse_toggle is right Ctrl, which swaps
  joystick and mouse: turned off, Ctrl being the fire button.
- `dosboxhost` runs PUAE too (any libretro core): DBP_DIR is the system
  and save folder.

## The MSX2+ on Android: blueMSX (2026-10-25)

`src/msx2/msx2_machine.c`, a third table for lr_frontend; eighth in
machine_list. blueMSX is `third_party/blueMSX-libretro` at e3086eb, a
submodule; the Hotbit is untouched (fMSX). **Ran on the Mini C**: Space
Manbow from msx2/, MSX2+, 59.92fps; 4% of the Mac's CPU.

- **Machines and Databases sit directly in the system folder**
  (msx2/system/Machines), not under bluemsx/ as the repository ships them.
  machineCreate() failing is that, and retro_load_game says only "load
  failed".
- **bluemsx_msxtype is the Machines folder's name**: the option lists
  generic ones, but any folder can be asked for. Complete with the
  owner's Shared Roms (iCloud, RetroArch data/System/Machines/Shared
  Roms, 63 ROMs): "MSX2+", "MSX2 - Brazilian" (Microsol disk), "MSXturboR".
  Ciel Expert 3 IDE, Hotbit 2.0 and the Gradiente Experts want ROMs of
  their own that he does not have there.
- **Clang 16+**: its callbacks take struct pointers where void* is
  declared; -Wno-error=incompatible-function-pointer-types (its Android.mk
  does the same). On the Mac its old zlib defines fdopen() as NULL and
  breaks the SDK: build with CC="cc -Dfdopen=fdopen -Wno-..." there.
- The MSX2 romset (No-Intro "Microsoft - MSX2.zip", 155 .rom) is on the
  Mini C's msx2/.
- **The machine is "MSX2+ - European"** (its ROMs ship in blueMSX's
  repository): the Japanese "MSX2+" put half the symbols elsewhere in
  BASIC; on the European one `print "ab";2+2` types right (only [ was lost
  in a run of symbols). The owner saw the mapping wrong on the Japanese.
- **The owner's One Chip MSX card boots** (2026-10-25, on the Mac and the
  Mini C: Nextor 2.1.4, NEXTOR.SYS 2.12, COMMAND2 2.44, A:\>, deep folders
  listed). A file over 2MB is taken as a Sunrise IDE hard disk
  (bluemsx_sunriseide_enable from msx2_machine.c), whose ROM on the card
  is Nextor's: Nextor-2.1.4.SunriseIDE.blueMSX.ROM from Konamiman's GitHub
  releases (Nextor is free), as Shared Roms/SUNRISEIDE.rom, the original
  kept as SUNRISEIDE-original.rom. MSX-DOS 2's Sunrise ROM reads FAT12
  only. Three things on the way:
  - **blueMSX loads that ROM by a relative path** ("Machines/Shared
    Roms/SUNRISEIDE.rom", addSunriseIde in Machine.c) where every other
    ROM path is made whole; not found, the controller comes up empty and
    the machine boots Disk BASIC 1.0 as if nothing were there.
    lr_frontend now chdir()s into the core's system folder.
  - **blueMSX keeps a disk's size in a signed int** (Disk.c fileSize[]):
    the 31GB card wrapped to 1.15GB and booted but could not read past
    that; a 2.4GB cut went negative and a 4GB one near zero, and neither
    booted. tools/msx_fat16_disk.py reads every file out by its 8.3 name
    and makes a fresh FAT16 one sector under 2GB, 32kB clusters: 6016
    files, 1.97GB, 84MB free ("OCM MSXFAT16.dsk" on the Mini C's msx2/).
  - The extracted copy at ~/Documents/ARRUMAR/MSXFAT16 is incomplete
    (zero-length files, 448MB of 1.97GB); read the .dd.

## The Linux board: a Sony VAIO from a pendrive (2026-10-27)

`src/boards/linux/` runs the Android app's machines on a VAIO VGN-SZ330P
(Core 2 T7200, 2GB, i915 framebuffer 1280x800, no UEFI) booted from a
pendrive: Alpine 3.24 diskless, its apkovl making tty1 run the pendrive's
`retro/start.sh`. **Ran on the VAIO 2026-10-27**: the MSX, the MSX2+, the
PC 386 with GP2, the Amiga (59.94fps, sound, joystick), the menu.
Switching off confirmed too. The owner uses a 2.4GHz Dell keyboard and mouse; the
VAIO's own trackpad never becomes an input device.

- **The same retro_board.c as Android**, and the same CMakeLists.txt
  (`if(ANDROID)` picks the platform). linux_main.c is fbdev (scaled to the
  height, 4:3 where asked), evdev with EVIOCGRAB, and the menu drawn in
  lib/pc8086's font; linux_audio.c is ALSA. F12 or the Menu key opens the
  menu on every machine; Ctrl+Alt+Del switches off.
- `tools/vaio/build.sh` builds in an x86_64 Alpine container (colima with
  Rosetta) with clang, the repo mounted at its own path (mac_media.S
  names the Mac ROM by it). `make_usb.sh` makes the pendrive's image,
  `install.sh` copies the build, the apks and the card folder onto it.
- **Diskless Alpine refuses a loose .apk** without
  `--force-non-repository` ("it would be lost on next reboot"). The
  container is not diskless and does not show it; the first two boots
  ended in a shell with libstdc++ and libasound missing.
- **The menu was taller than the screen** (816 rows of 800), started at
  row -8, and fill() did not clip there: it wrote in front of the
  framebuffer, the list showed and then it crashed. fill() clips all four
  sides now, and the rows follow the screen.
- **A crash leaves the console in KD_GRAPHICS**, and the shell after it is
  invisible: retro puts text mode back on SIGSEGV and the like.
- **Switching off goes through init** (SIGUSR2 to busybox init is
  poweroff), so OpenRC puts the pendrive back read-only; inittab's
  ctrlaltdel is poweroff too, for when retro is not running.
- `retro/log.txt` on the pendrive is the last run, `log-anterior.txt` the
  one before.
- **Test on the Mac first: `tools/vaio/run.sh`** runs build/vaio/out's
  retro in the container with the screen a file (RETRO_FB, 1280x800) and
  keys from a script (RETRO_KEYS, evdev codes by the second), and writes
  the screen out as a PNG. It reproduced the PC's crash in one go; every
  machine boots on it, ScummVM included. No sound card there: "sound 0 Hz"
  in the log is that, not the core.
- **The PC and the C64 find the card by PC_ROOT and C64_ROOT**, which
  android_jni.cpp set and linux_main.c did not: on the VAIO the PC said "no
  disk images on the card". And a key typed into the PC with no disk wrote
  into a core never started: pc_machine.cpp ignores keys until it boots.
- **The menu's font is ASCII**: accented names are drawn without the accent
  ("cartao"), not as code page 437 garbage.
- **ScummVM**: `tools/vaio/build_scummvm.sh` builds its core for x86_64
  (the Android engines, LITE=1). Its makefiles need bash, the target named
  and DETECTION_STATIC=1 (else they build base/detection as a program
  first), and DETECT_OBJS given once on the command line (they take the
  engine list in twice and the link sees each detection.o twice).

## The Agenda on the Paper Mono (2026-11-30)

The owner's Agenda apps (`~/github/Agenda-PaperS3`: Início, Agenda,
DayLog, Aniversários, Dinheiro, Sincronizar) are the first choice of the
Paper Mono's boot menu (his request): the device has two 8MB slots and no
room for a third. **Seen on the device by the owner**: readable in 1 bit,
touch right, saves to the card, the five computers unchanged.

- **A Machine, not a second path through main.cpp**
  (`src/boards/eink/agenda_machine.cpp`): run() is the Agenda's loop, with
  board_ui(1) on for good, so taps come through main.cpp's menu queue and
  GPIO3 still refreshes and, held, goes back to the boot menu. Its exit
  tile reads "Menu" (AGENDA_EXIT_LABEL) and restarts into the boot menu.
- **Built from Agenda-PaperS3's checkout, not copied**:
  `lib/agenda/library.json` points srcDir at `../../../Agenda-PaperS3/src`
  (the two repos side by side in ~/github), model/store/ui/sync plus
  hw/net.cpp and kindle/scale.cpp. papermono and papers3.
- **The picture** (`agenda_view.cpp`): the Kindle port's scale, 540x960 to
  450x800, held upright with the buttons on the LEFT (the owner holds the
  other apps that way; buttons right was the first try), grey to black
  under 128 (`agenda limiar N` on the console). `tools/agenda_eink` turns
  Agenda-PaperS3's host captures into what the panel shows; check there
  first.
- **No BLE while the Agenda runs** (hid_report NULL, main.cpp skips
  ble_keyboard_init): with NimBLE up, 2.3kB of internal RAM were left and
  Sincronizar could not have run; without it 67kB, and small allocations
  go to PSRAM (heap_caps_malloc_extmem_enable(16)).
- **TLS in PSRAM** (mbedtls_platform_set_calloc_free in agenda_machine.cpp):
  this framework builds mbedTLS internal-only, and the handshake failed
  with 21kB internal free, 11kB the largest block (-32512). With it,
  **Sincronizar ran on the device 2026-11-30**, first `SYNC TESTE` and then
  a real one with the owner's OK (over his iPhone's hotspot: 4 calendars,
  227 events, 2 deletes in iCloud, 60s; internal free stayed ~21kB).
- Each Wi-Fi start leaves ~18kB of internal RAM behind (64kB free before
  the first, ~46kB after); later runs lose no more.
- **The PaperS3 carries it too** (2026-11-30, the owner's test machine,
  beside its own Agenda in app1): 1:1 on its 960x540 panel, held as its own
  Agenda holds it; both read the same files on the card. Seen right on the
  device by the owner. `tools/agenda_eink` takes EINK=PAPERS3.
- **One click of the power button switches the Paper Mono off**
  (2026-11-30, `EINK_POWER_BUTTON`, main.cpp's power section): the click
  reaches only the M5PM1 PMIC, freeink-sdk's InputManager turns it into
  BTN_POWER, and m5pm1::requestShutdown() cuts the power, as CrossPlay
  does. The Agenda first writes DESLIGADO over its bottom bar
  (board_power_off_pending/board_power_off in board_eink.h), the board
  does a full refresh, then the cut; the panel keeps that picture. Other
  machines get a "Desligado" box. Two things that bit: the click that
  switches it on is still in the PMIC at boot and read as a new one
  (clicks in the first 3s are ignored), and a time stored as `millis() | 1`
  wrapped on even milliseconds and put the box up before the Agenda drew
  (it takes ~380ms). `desligar` on the console does the same. Seen right
  by the owner. The PaperS3's side button never reaches the firmware.
  **The panel is powered down before the cut** (panel_power_down():
  epd.deepSleep(), the controller's high voltage off and its deep sleep,
  as CrossPlay does before its PMIC shutdown). Cut with the controller
  still powered, the screens before the last one came back through it,
  faintly, within minutes of lying off (the owner's photo, 2026-12-03);
  with it, the screen stayed clean.
- **The Paper Mono's frontlight at CrossPlay's level** (2026-12-02,
  `frontlight.cpp`): at boot the RetroComputer reads `frontlightOn` and
  `frontlightBrightness` (0-100) from CrossPlay's /.crosspoint/settings.json
  on the card and sets the same percentage through freeink-sdk's
  FrontlightManager, as CrossPlay's HalFrontlight does; off before the power
  cut. The owner's choice: no buttons for the light, it is set in CrossPlay.
  FrontlightManager wants a `Logging.h` from the firmware (CrossPlay has its
  own): src/boards/eink/Logging.h maps its LOG_* onto Serial. Seen lit by
  the owner (20%).
- Wi-Fi: the iPhone's hotspot associates in ~130ms but hands out an
  address after 5-17s; Agenda-PaperS3's connect() waits up to 45s once
  associated. `wifi scan` and `wifi teste` on the console show it.
- **On Android too** (2026-12-02, `src/boards/android/agenda_android.cpp`,
  first in machine_list): the HiBreak and the Mini C, seen and synced by
  the owner on both ("excelente"). Held upright (display_set_portrait),
  filling the panel at any scale, nearest pixel (display_set_fit:
  1.53x on the HiBreak, ~1.95x on the Mini C), white bands; taps where the
  finger is through retro_board_tap_hook. Data under the card folder
  (/sdcard/RetroComputer/agenda...). Sincronizar's HTTPS is Kotlin's
  RetroNative.httpRequest, a TLS socket with HTTP/1.1 by hand, because
  HttpURLConnection refuses PROPFIND and REPORT; the system's certificates
  and Wi-Fi. `agenda/sync-teste` on the card makes it a dry run, as on the
  Kindle. Android only in CMake (the Linux board lacks fit and taps);
  tools/androidhost builds it and takes RETRO_CARD and RETRO_TAPS. The APK
  now needs INTERNET. Installing it over the October builds failed on the
  signature: both devices were uninstalled (app settings lost, the card
  folder kept), MANAGE_EXTERNAL_STORAGE granted again by appops, the
  chosen machine set by `run-as ... files/cyd.machinename`.
- The Paper Mono's card holds the PaperS3's agenda data, its icloud-estado.txt
  included, so the two devices sync as twins; /config/icloud.txt was sent
  by the owner (never read it).

## The Palm on the Paper Mono (2026-12-03)

A Palm V with Palm OS 3.3, last in the Paper Mono's machine_list
(`src/boards/eink/palm_machine.cpp`, `src/palm/`). The core is
CloudpilotEmu, **a submodule at 3f854ef3** (GPLv3, POSE's descendant, UAE's
68000), with `patches/cloudpilot/esp32.patch` applied by the build.
`tools/palm_core.py` builds it in an environment of its own; the ROM is
`/palm/Palm-V-3.3-en.rom` on the card, never in the repo. **The owner found
Graffiti "bem usável" on the device on 2026-12-03.** Use `tools/palmhost`
first: the same palm_core.cpp on the Mac, PNG shots, sessions, and
PALM_SPEED / PALM_BURST / PALM_COALESCE to play the board's slowness.

- **int32_t is int in the core** (palm_int.h, -D__INT32_TYPE__): Xtensa's
  is long and the core's overloads assume otherwise. Only palm_core.cpp
  sees the core; everything else gets palm_core.h, plain C, no Arduino.h.
- **Memory**: the opcode and bank tables (256kB each) and everything from
  16 bytes up go to PSRAM (heap_caps_malloc_extmem_enable(16) before boot:
  the core's small allocations emptied internal RAM and printf's lock
  aborted; 2048 boot-looped). The ROM is read once, with 32kB room in
  front, and the ROM bank adopts that buffer (PalmRomImage): with two
  copies PSRAM had no 1.3MB block left.
- **Speed: 35% of a Palm V** (2026-12-03, from 21.5%; `palm bench` on
  the console opens the four apps and prints it, so measure with that).
  What moved it: the hardware tick (DispatchCycle) every 64 cycles instead
  of every instruction (PALM_CYCLE_BATCH, flushed before any register
  access in EmBankRegs), a 256-bit filter in front of MetaMemory's
  breakpoint set, and **the 100 most run UAE opcode handlers in IRAM**
  (tools/palm_hot_ops.txt, 95% of the instructions, made from palmhost's
  `ops` with PALM_COUNT_OPS; a forced-include header gives them
  `.iram1.palmop`). That is how umac's Musashi is fast here too. 150
  handlers overflow dram0_0_seg; the 100 cost ~10kB of internal RAM for
  every machine. SCons does not see the forced header: delete cpuemu.c.o
  when the list changes. Measuring the memory accessors (PALM_PROFILE_MEM)
  costs a quarter of the speed itself. -Os for the core changed nothing.
  The owner, with a stylus: "bem usável". **A direct path for RAM and ROM
  reads** (a 128-slot table beside gEmMemBanks, skipping the bank table and
  the indirect call) was measured slower, 34.2% against 36.2-37.3% on the
  same session: the read itself, in PSRAM, is the cost, and the inline
  check fattened the IRAM handlers. Removed; do not redo it.
- **The Palm's cost to the other machines** (2026-12-03): the core's
  statics are ~22kB of internal RAM on every machine and its IRAM code
  more, and with them the Mac's BLE could not get the 30kB block its
  controller asks for (`BLE_INIT: Malloc failed`, then a crash and a
  restart into the Mac again). Not the hot handlers alone: with none in
  IRAM it still failed at 38kB free. What gave it back: fMSX's cheat
  tables (MCFEntries, CheatCodes, 37kB) cut to MAXCHEATS=8 on the e-ink
  boards; nothing here loads a .CHT/.MCF. The Mac then had 67kB before
  BLE and 27.6kB after; the MSX 55kB and 15.2kB. To switch machines with
  nobody at the board: reset (esptool chip-id), `t X Y` ~3.8s later in
  the boot menu, `d` dumps the panel to see where. The clock rate changes after
  boot (PLL 4 to ~16.6MHz): read it every time.
- **The pen, which is what made Graffiti work**: with the finger down the
  Palm OS polls EvtGetPen in a loop and takes a position every ~7ms of its
  own time, ~40ms of the board's. Every touch sample handed over (every
  11ms) left 39-67 queued after a stroke, 2-4s to drain, and the core's
  queue of 20 dropped the oldest, so Graffiti read them wrong. Now only the
  latest position waits in palm_machine.cpp and goes over when the Palm has
  taken the one before; the core's pen queue is 128; the run loop yields
  every 20ms. On the console each stroke prints its samples, the queue at
  pen-up and when the LCD changed.
- **Palm OS 2.0 was measured and is no faster**: a stroke costs the same
  cycles, opening apps more. Its first-boot calibration never accepted the
  second target on the host; PenCalibrate is taken as identity below OS 3.
- The bottom row is the hardware buttons with the ROM's own icons (the
  Buttons panel's Tbmp 1000-1004, palm_rom_icons), the rocker as arrows.
- **Apps from the card**: every .prc/.pdb in /palm/instalar is installed
  once the UI is up (or on `palm instala`), moved to /palm/instalados, and
  the session saved; Memo Pad is opened after, because the launcher does
  not rescan while it is open. On the device since 2026-12-03: Bejeweled!,
  Mars Needs Cows, Mummy Maze, LoanWiz Pro (the owner's choice: the games
  that run on 3.3 and LoanWiz; Solitaire is a Fatal Exception, SplashMoney
  and SplashID want OS 4, and a Palm Vx's 8MB RAM does not fit in 8MB of
  PSRAM). They came from the Kindle's Vx session (palm-emulator's preview,
  `backup:`).
- **The Agenda goes into the Date Book, one way** (2026-12-03,
  `palm_datebook.cpp`, where the Agenda is built in): on entering the Palm
  the Agenda's files become a DatebookDB.pdb (its own appointments, the
  series, the iCloud copy minus what the Agenda hides as its own, the
  birthdays yearly), read by the Agenda's own parser; if its hash differs
  from the last one in /palm/agenda-sinc.txt it replaces the Palm's whole
  Date Book, so what is typed there is lost (the owner's choice). The
  Date Book app is left for Memo Pad first: with it open the install
  fails (-6, seen in palmhost). The hash is written only after the
  session holding it is saved. `tools/palm_datebook` builds the same file
  on the Mac; it is byte for byte palm-emulator's agenda2datebook.py on
  three cards. `palm agenda` on the console forces it. **Seen by the
  owner in the Date Book on the Paper Mono and the PaperS3**: "está tudo
  lá".
- `where on`/`off` in palmhost histograms the PC; the ROM's MacsBug names
  resolve with the big ROM based at 0x10C08000.

## Lite: the Agenda, the MSX and the Palm (2026-12-03)

`pio run -e papermono-lite` and `-e papers3-lite` (platformio.ini,
[eink_lite]): the same slots as the full builds (app1 on the Paper Mono,
app2 on the PaperS3), without the Spectrum, Mac, C64 and PC. 3.8MB of
flash instead of 6.7MB; on the Paper Mono 108kB of internal RAM free in
the Palm (29kB in the full build). Both devices run it since 2026-12-03,
the owner's request. The chosen machine is kept by name, so the Palm
stays chosen across full and Lite.

- **The Palm on the PaperS3** (only in papers3-lite): the picture fills
  the panel's width, PW/160 = 3.375 panel pixels a Palm pixel (nearest,
  columns of 3 and 4; PS() in palm_machine.cpp), the button bar in what is
  left. On the Paper Mono PS() is exactly 3x and nothing moved. 40% of a
  Palm V there, 36-37% on the Paper Mono.
- **The Palm's four greys are dithered** (2x2 ordered, fixed to the
  panel's pixels: light grey 1 of 4 black, dark grey 3 of 4). Both panels
  are driven 1-bit, the PaperS3's fast mode too; real greys there would
  be a new driver or the ~400ms waveform. The games in 2-bit (Mummy Maze,
  Mars Needs Cows) were "bem ruins" in black and white; the owner on the
  PaperS3 with the dither: "Ficou bom".
- **The session saves itself 30s after the last touch**: the PaperS3's
  side button never reaches the firmware, and a reset lost everything
  since the last `palm salva`.
- **board_sd_lock()**: SdFat is not safe from two tasks. A `put` over the
  cable while the Palm installed an app and saved its session left the
  PaperS3's card answering nothing ("SD card not detected", CMD0 0xFF)
  until it was taken out and put back; the Paper Mono's "NO ROM ON THE
  CARD" that morning was likely the same. The console's put/get/rm/ls and
  the Palm's card work now take the lock.

## The Paper Mono: MSX, Spectrum and Macintosh (2026-09-28 night)

`pio run -e papermono` carries all three, chosen at boot (chooser.cpp,
ui.cpp). **Built and host-tested, never run on the device** as of the
morning of 2026-09-29; the last device run was the Mac-only firmware.

- **The 8-bit machines draw through `display8.c`**, the Paper Mono's
  display.h: 2x, four machine pixels to a panel byte, tone by contrast
  with the border. `tools/eink_test` `zx` and `msx` run the real
  machines through it on the host (tools/hostshim stands in for the
  ESP-IDF headers, with simulated time); use them before guessing.
- **One canvas** (panel.cpp): the Mac's picture, display8 and the menus
  all draw into it, with a message box on top (the BLE pairing code).
- **Touch**: menus get taps through a queue (board_take_tap); the Mac gets
  the trackpad; an 8-bit machine gets "a tap opens the selector".
  GPIO2 is the mouse button on the Mac and opens the selector otherwise.
  GPIO3 held 2s restarts into the boot menu.
- **BLE** is src/boards/common/ble_keyboard.cpp with BLE_KEYBOARD_PASSKEY:
  the PaperS3's pairing (display-only, code 123456 shown on the panel,
  extended advertising, no connection-parameter updates).
- **Two collisions** when the Mac and the MSX first linked together: umac's
  scc.h against fMSX's SCC.h on a case-insensitive disk, and a global
  `overlay` in both. umac's are renamed; see lib/umac/README.md.
- The MSX is paced to 60Hz in platform_glue.c (never waits on the CYD);
  the Spectrum's FLASH is steady under DISPLAY_STEADY.
- Touch is retried three times at boot (the FT6336 that does not answer
  after a serial reset).

## The Paper Mono and the Macintosh

A second board, `src/boards/eink/`: M5Stack Paper Mono, ESP32-S3,
8MB PSRAM, 800x480 1-bit SSD1677 e-ink, FT6336 touch. Different chip and
toolchain from the CYD (pioarduino, Arduino core 3.3), with the hardware
driven by **freeink-sdk, a git submodule pinned to `6dfe245`, the commit
CrossPlay runs on this same device**. Do not move it to a newer SDK
without a reason; that commit is the one known to light this panel.

The first machine on it is a **Macintosh Plus** (`pio run -e
papermono`, `src/mac/`, `lib/umac/`). Status as of 2026-09-28:
**runs on the device** (flashed to app1 beside CrossPlay in app0; otadata
selects which). Measured there: 175-181% of a Mac Plus, fast refresh
~320-400ms, Finder reached and a serial-console double-click opens the
disc, and **the owner double-clicked the disc icon with a finger** on the
panel, so the picture is the right way round and touch drives the pointer.

- `src/mac/mac_core.c` is plain C with no board in it; `mac_machine.c` is
  the ESP32 task loop and the Machine table. The split exists so
  `tools/machost` can build the same core on the Mac. **Use machost before
  reasoning about anything the Mac does**: 30 emulated seconds of boot
  take under a second there, and it takes PNG screenshots.
- The boot is **~30 emulated seconds**, most of it the ROM testing 4MB of
  RAM. A screenshot at 20s shows a grey screen and looks like a hang. It
  is not one; this cost an hour on the first run.
- Touch is an absolute mouse written into the ROM's cursor globals
  (MTemp, RawMouse, CrsrNew), and **a button change waits until the
  `Mouse` global has caught up**. Deliver both at once and the click lands
  where the cursor was. Verified on the host: menus open, icons
  double-click.
- `display_mono.h` is the 1-bit framebuffer handoff: the machine attaches
  its framebuffer once and never waits; the board compares and refreshes
  on its own schedule (`panel.cpp`). The Paper Mono driver has no partial
  window, so every refresh is the whole panel; the waveform, not the 48kB
  of SPI, is what takes the time. `s` on the console reports refresh times
  and emulation speed.
- **The device is held upside down**, buttons along the top, because at
  the bottom the hand kept pressing them (owner's request, 2026-09-28).
- **The Mac is 512x342, scaled 1.40x** (nearest-pixel, 719x480 centred).
  It started at the panel's native 800x480; the owner found it too small
  to read. `src/boards/eink/picture.h` holds the scale and the
  upside-down flag, and both the picture and touch go through it.
- **Touch is a trackpad** (`trackpad.c`, plain C): drag pushes the
  pointer with acceleration, tap clicks, tap-tap double-clicks,
  tap-then-drag holds the button. GPIO2 is the mouse button, GPIO3 a full
  refresh, read straight off the pins (InputManager's two-button logic
  reports presses only on release). Replaced pointing straight at things
  because a finger is too big for a Mac close box. Three bugs were found
  by `tools/eink_test` before the device saw any of it: the slop
  catch-up getting fast-end acceleration (every push overshot), a
  double tap holding the button 20ms (the Mac saw one click), and the
  sad Mac below.
- **Input has its own task (10ms, core 0, above the board task).** The
  first trackpad build on the device read touch from the same loop as the
  panel refresh, which blocks ~400ms, and pointer movement keeps the panel
  refreshing back to back: touch was sampled once in ~450ms. The owner
  saw a jumping pointer, lost taps, a double-click arriving seconds late
  and buttons that never registered. The host test could not see any of
  it, because it has no refresh. `s` now prints the longest gap between
  input samples; it should stay near 10ms.
- **Only `FULL_REFRESH` clears ghosting on this panel.** The Paper Mono
  driver treats `RefreshMode::Full` as its one corrective mode;
  `HALF_REFRESH` is an ordinary update. The first builds used HALF for
  "clean" and the owner watched the ghosting pile up with the button doing
  nothing. With FULL the screen came out clean. But FULL here is not a
  flashing clean either: this driver has none, and it drives every pixel
  through the ordinary waveform (~395ms, same as fast), which under the
  desktop pattern reads as the whole screen blinking. Cleaning after 1.5s
  idle / 10 fast / cap 60 blinked every ~20s and was too much; now 4s idle
  after 30 fast, cap 200. `s` prints why each clean ran.
- **Pointer movement: the first trackpad's is the one to keep.** Held
  still until the 14px tap slop, then caught up and followed. Smallest
  nudge ~6 Mac pixels, which the owner found fine ("anda bem o
  suficiente"). Two finer versions (following from the first pixel;
  following after a 6px slop without catch-up) felt erratic on the device
  and were undone. Raw touch samples (`r`) showed the FT6336 is clean: a
  still finger reports the same point every sample, a moving one 1-6px
  steps every ~11ms. So jitter was not it; do not re-add filtering for it.
- **Window refreshes were tried and removed.** Measured: 2.3s per window
  refresh against ~400ms whole-panel, input blocked up to 2s behind them,
  the pointer leaping and the screen darkening.
- **The controller does not sleep between refreshes** (removed
  2026-09-29). Sleeping it did not stop a still screen darkening (the
  owner saw it darken with five sleeps logged), and waking it pulses the
  panel reset over the I2C bus the touch panel reads from another task:
  touch died for a session, the input task hung in its first read, and the
  refresh button froze the board. An awake controller never touches I2C.
  The input task's reads still take an I2C mutex (panel_set_i2c_lock).
  What darkens the screen is still unknown; a full refresh clears it.
- **The text caret is not shown blinking.** TeachText's caret is one
  1-pixel column 16 tall, blinking about twice a second (measured with
  machost); every blink was a refresh and an editor never let the panel
  rest. `panel.cpp` skips a change that is one bit in one byte column
  under 24 rows. A typed letter is 6+ pixels wide and goes out at once.
- Measured on the device (2026-09-28, three minutes of use): input sampled
  every 11-13ms, fast refresh 398-407ms, emulation 154-206% of a Mac Plus.
  Tap-then-drag on a menu works and the owner is happy with it; the
  pointer speed is "good enough".
- **The Mac's keyboard is US-International** (`mac_core.c`, the PaperS3
  MicroBASIC's dead_keys.h rules): ' ` ^ ~ " are dead keys, and a composed
  letter goes over as the Mac's own Option sequence (Option-e then e for
  e-acute; Option-c for c-cedilla), so the Mac draws it in its own font.
  machost's `text` command tests it: "Ol'a, voc^e ... a'c'ucar, caf'e"
  comes out "Olá, você ... açúcar, café" in TeachText. **Capitals depend
  on the System** (measured 2026-09-29 by reading MacWrite's text out of
  RAM with machost's `ram`): System 3.2, the Paper Mac's, composes only
  É À Ã Õ Ñ Ä Ö Ü Ç and types ´A for Á; the other capitals go over as
  3.2's own Shift-Option key (Á is Shift-Option-Y), chosen by SysVersion
  (0x15a), which 3.2 leaves at 0. Only Times, Helvetica and Courier have
  glyphs for them; Geneva, New York, Chicago and Monaco show a box, on
  System 6 too. machost's `mod M U` presses a key with any modifiers.
- **Never write the cursor globals during boot.** The ROM's RAM test
  reads its patterns back and a pointer write in the middle is a sad Mac,
  03FFFF. `mac_core.c` waits for CrsrCouple == 0xFF and Mouse on screen.
- **Run `tools/eink_test` after touching picture.h, trackpad.c or
  the pointer code.** Its probes were wrong three times before they were
  right (a desktop pattern looks like a title bar; the cursor sprite
  moving is not the screen changing), so read the PNGs it writes, not
  only its verdicts.
- ROM and disc come from `roms/mac/` (gitignored) through
  `tools/local_mac.py`, which checks for the v3 ROM (4D1F8172) and links
  both in with `.incbin`. Never commit them.
- Partition table `partitions-papermono.csv` is CrossPlay's, byte for byte.
  The Mac goes into **app1 (0x800000)**; CrossPlay stays in app0. Which one
  boots is otadata at 0xe000: sequence 2 in the second entry picks app1,
  and the CRC is `zlib.crc32(seq_le32, 0xffffffff)`. The original otadata,
  the table and a full app0 image are in
  `~/github/_backups/papermono-2026-09-28/`; writing back `pm_ota.bin`
  returns to CrossPlay. Never `pio run -t upload` here: it writes app0.

## The ROMs on this Mac (listed 2026-12-03)

All gitignored; never commit or publish any of them. In the checkout:

- `hotbi13p/`: the Hotbit HB-8000's own dumped BIOS, `hotbit13p.rom`
  (MD5 e113b7f5...), the source of src/msx/hotbit_bios_data.c, with
  MAME's printer and sound ROMs beside it (not used here).
- `roms/mac/`: `macplus.rom` (the v3 ROM, 4D1F8172), `papermac.img` (the
  disc built in; `boot.img` is the same file), `system608.img`,
  `system701.img`.
- `roms/c64/`: kernal, basic, chargen, 1541 (tools/make_c64_roms.py
  patches the KERNAL).
- `roms/pc/EGA.CPI`: the code page 437 font (tools/make_pc_font.py).
- `roms/palm/`: `Palm-V-3.3-en.rom` (MD5 6b347dad..., the one the card
  carries as /palm/Palm-V-3.3-en.rom) and `Palm-OS-2.0-Pro-en.rom` (the
  one measured no faster).
- `roms/TK95.ROM`: a TK95 (Spectrum clone) ROM, 16kB.
- `roms/spectrum/`: the 30 tapes; `roms/spectrum-snaps/` the 28
  snapshots made from them; `roms/spectrum-tapes-kept/` Avalon and
  Thrust, which would not convert.

**Palm ROMs outside the checkout**: `~/Downloads/Palm OS ROMS/` holds the
owner's collection: Palm V 3.1, 3.3 and **4.0** (`Palm-V-4.0.rom`), Vx
4.0 and 4.1, IIIx 3.1, IIIx/V 4.1, III 3.3 and 3.5, IIIc 4.0, the 3.5
colour ROM, VIIx 3.5, m100 3.51, m105 3.5.1, m125, m130, m500, m505,
m515, m520, the 2.0 Pro and Personal, Tungsten W, E2, E3 (CloudPilot),
TX, i705, AlphaSmart Dana and rePalm. The palm-emulator checkout has
only the V 3.3. RetroArch's bios folder in iCloud also has palmos40
(m500) and palmos41 (m515).

**The Palm stays on OS 3.3** (the owner's choice, 2026-12-03, with the
3.5 ROMs in hand). 3.5 brings colour, 16 greys and the command bar,
none of which a 1-bit panel shows, and is heavier at 35-40% of a Palm V.

## Licensing (do not relax this casually)

`LICENSE` at the repo root is MIT but explicitly scoped (see its "NOTE ON
SCOPE" section) to only the original glue code - not the vendored
`lib/fmsx_core/` core, which is under Marat Fayzullin's fMSX/EMULib
license (personal-use-only, not commercial-redistribution-friendly). Full
texts for every vendored/adapted piece are in `third_party_licenses/`.
`lib/umac/` is MIT except its disc driver (Basilisk II) and key code
table (Mini vMac), which are GPLv2; see
`third_party_licenses/umac_and_musashi.txt`.
`third_party/cloudpilot-emu` (the Palm) is GPLv3, a submodule with its
own licence, like lib/c64; `patches/cloudpilot/` are changes to it.
Keep this distinction intact in any future README/LICENSE edits.
