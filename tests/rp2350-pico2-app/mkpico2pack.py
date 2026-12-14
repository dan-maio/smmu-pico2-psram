#!/usr/bin/env python3
"""
mkpico2pack.py - build the read-only 4 MB-Flash asset pack for rp2350-pico2-app.

Layout (little-endian, every entry 4 KB aligned):
  0x000  char     magic[8]     "SMMUP2A1"
  0x008  uint32   count
  0x00C  uint32   total        size of the whole pack in bytes
  0x010  entry    e[count]     32 bytes each:
           char   name[16]     NUL padded
           uint32 offset       from the start of the pack
           uint32 size         bytes
           uint32 crc32        zlib CRC-32 of the data
           uint32 param        entry specific

Entries (~1.57 MB total, fits easily in standard Pico 2's 4 MB Flash):
  atlas.rgb565  1024 KB  512 tiles x 32x32 RGB565 (2x larger than 520 KB SRAM)
  waves.q15      512 KB  16 waveforms x 16384 Q15 samples (48 kHz synth)
  calib.q16       64 KB  16384 Q16.16 sensor calibration entries
"""

import math
import struct
import sys
import zlib

ALIGN = 4096


def rgb565(r, g, b):
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | ((b & 0xF8) >> 3)


def make_atlas():
    """1 MB sprite/tile atlas: 512 tiles of 32x32 RGB565 pixels."""
    ntiles = 512
    out = bytearray(ntiles * 32 * 32 * 2)
    pos = 0
    for t in range(ntiles):
        r0 = (t * 29 + 17) & 0xFF
        g0 = (t * 61 + 43) & 0xFF
        b0 = (t * 97 + 89) & 0xFF
        for y in range(32):
            for x in range(32):
                border = (x == 0 or y == 0 or x == 31 or y == 31)
                checker = ((x ^ y) & 4) != 0
                if border:
                    px = rgb565(240, 240, 240)
                elif checker:
                    px = rgb565((r0 + x * 6) & 0xFF, (g0 + y * 6) & 0xFF, b0)
                else:
                    px = rgb565(r0 >> 1, g0 >> 1, (b0 + (x + y) * 3) & 0xFF)
                struct.pack_into("<H", out, pos, px)
                pos += 2
    return bytes(out), ntiles


def make_wavetables():
    """512 KB wavetable bank: 16 waveforms x 16384 int16 (Q15) samples."""
    n = 16384
    waves = 16
    out = bytearray(waves * n * 2)
    pos = 0
    for w in range(waves):
        k = w & 7
        detune = 1.0 if w < 8 else 1.0 + 0.015 * (k + 1)
        for i in range(n):
            ph = 2.0 * math.pi * i / n
            if k == 0:
                v = math.sin(ph)
            elif k == 1:
                p = i / n
                v = 4.0 * p if p < 0.25 else (2.0 - 4.0 * p if p < 0.75 else 4.0 * p - 4.0)
            elif k == 2:
                v = 0.0
                for h in range(1, 9):
                    v += ((-1) ** (h + 1)) * math.sin(h * ph) / h
                v *= 0.62
            elif k == 3:
                v = 0.0
                for h in range(1, 16, 2):
                    v += math.sin(h * ph) / h
                v *= 0.78
            elif k == 4:
                v = 0.45 * math.sin(ph) + 0.30 * math.sin(2 * ph) + 0.18 * math.sin(4 * ph) + 0.07 * math.sin(6 * ph)
            elif k == 5:
                v = math.sin(ph + 1.5 * math.sin(2 * ph))
            elif k == 6:
                v = 0.6 * math.sin(ph + 0.9 * math.sin(3 * ph)) + 0.4 * math.sin(5 * ph)
            else:
                v = 0.50 * math.sin(ph) + 0.30 * math.sin(2 * ph + 0.4) + 0.20 * math.sin(3 * ph + 1.1)
            if w >= 8:
                v = 0.75 * v + 0.25 * math.sin(2.0 * ph * detune)
            s = max(-32767, min(32767, int(round(v * 32767.0))))
            struct.pack_into("<h", out, pos, s)
            pos += 2
    return bytes(out), waves


def make_calib():
    """64 KB sensor calibration table: 16384 int32 Q16.16 entries."""
    n = 16384
    out = bytearray(n * 4)
    for i in range(n):
        x = i / float(n)
        y = 20.0 + 80.0 * x + 5.0 * math.sin(math.pi * x)
        struct.pack_into("<i", out, i * 4, int(round(y * 65536.0)))
    return bytes(out), n


def main():
    if len(sys.argv) < 2:
        print("Usage: mkpico2pack.py OUT.bin")
        return 2
    out_path = sys.argv[1]

    atlas, ntiles = make_atlas()
    waves, nwaves = make_wavetables()
    calib, ncalib = make_calib()

    entries = [
        ("atlas.rgb565", atlas, ntiles),
        ("waves.q15", waves, nwaves),
        ("calib.q16", calib, ncalib),
    ]

    header_size = 16 + 32 * len(entries)
    offset = (header_size + ALIGN - 1) // ALIGN * ALIGN
    dirs = []
    blobs = []
    for name, data, param in entries:
        dirs.append((name, offset, len(data), zlib.crc32(data) & 0xFFFFFFFF, param))
        blobs.append((offset, data))
        offset = (offset + len(data) + ALIGN - 1) // ALIGN * ALIGN
    total = offset

    pack = bytearray(total)
    struct.pack_into("<8sII", pack, 0, b"SMMUP2A1", len(entries), total)
    for i, (name, off, size, crc, param) in enumerate(dirs):
        struct.pack_into("<16sIIII", pack, 16 + 32 * i,
                         name.encode().ljust(16, b"\0"), off, size, crc, param)
    for off, data in blobs:
        pack[off:off + len(data)] = data

    with open(out_path, "wb") as f:
        f.write(pack)
    for name, off, size, crc, param in dirs:
        print(f"  {name:16s} offset 0x{off:06x} size {size:7d} crc 0x{crc:08x} param {param}")
    print(f"  total {total} bytes ({total // 1024} KB)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
