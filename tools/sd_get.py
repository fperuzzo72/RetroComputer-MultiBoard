#!/usr/bin/env python3
"""Read files off the e-ink board's SD card over the USB serial line.

    python3 tools/sd_get.py [--port /dev/cu.usbmodem101] [--out DIR] /card/path...

The firmware's `get <path> <offset> <length>` console command (main.cpp)
answers "data <size> <offset> <length>", that part as hex lines of 64
bytes, then "end <crc32>". Asked 4kB at a time, each part checked and
asked again if it came wrong (whole files lost lines over USB). Other output from the board on the same line (logs) is skipped.
Spaces in names travel as '|'. Needs pyserial: run with PlatformIO's
python (~/.platformio/penv/bin/python) if the system's has none.
"""
import argparse
import os
import re
import sys
import time
import zlib

import serial

HEX = re.compile(rb"^[0-9a-f]{2,128}$")


CHUNK = 4096


def get_part(port, path, offset, length):
    """One part of the file: (file size, bytes), or None if it came wrong."""
    port.reset_input_buffer()
    port.write(("get %s %d %d\n" % (path.replace(" ", "|"), offset, length)).encode())
    head = None
    data = bytearray()
    end = time.time() + 10
    while time.time() < end:
        line = port.readline().strip()
        if not line:
            continue
        if head is None:
            if line.startswith(b"error"):
                raise RuntimeError(line.decode(errors="replace"))
            if line.startswith(b"data "):
                head = [int(v) for v in line[5:].split()]
            continue
        if line.startswith(b"end "):
            crc = int(line[4:], 16)
            if len(data) == head[2] and (zlib.crc32(data) & 0xFFFFFFFF) == crc:
                return head[0], bytes(data)
            return None
        if HEX.match(line) and len(line) % 2 == 0:
            data += bytes.fromhex(line.decode())
    return None


def get(port, path):
    out = bytearray()
    size = None
    while size is None or len(out) < size:
        for attempt in range(8):
            part = get_part(port, path, len(out), CHUNK)
            if part:
                break
        else:
            raise RuntimeError("part at %d kept coming wrong" % len(out))
        size = part[0]
        if not part[1] and len(out) < size:
            raise RuntimeError("empty part at %d" % len(out))
        out += part[1]
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/cu.usbmodem101")
    ap.add_argument("--out", default=".")
    ap.add_argument("paths", nargs="+")
    a = ap.parse_args()
    port = serial.Serial(a.port, 115200, timeout=1)
    time.sleep(0.5)
    ok = True
    for path in a.paths:
        try:
            data = get(port, path)
        except RuntimeError as e:
            print("%s: %s" % (path, e))
            ok = False
            continue
        dest = os.path.join(a.out, os.path.basename(path))
        with open(dest, "wb") as f:
            f.write(data)
        print("%-60s %8d bytes ok" % (path, len(data)))
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
