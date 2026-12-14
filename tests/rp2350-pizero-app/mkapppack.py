#!/usr/bin/env python3
"""
mkapppack.py - build the read-only flash asset pack for rp2350-pizero-app.

Layout (little-endian, every entry 4 KB aligned):
  0x000  char     magic[8]     "SMMUAPP1"
  0x008  uint32   count
  0x00C  uint32   total        size of the whole pack in bytes
  0x010  entry    e[count]     32 bytes each:
           char   name[16]     NUL padded
           uint32 offset       from the start of the pack
           uint32 size         bytes
           uint32 crc32        zlib CRC-32 of the data
           uint32 param        entry specific
"""

import math
import struct
import sys
import zlib

ALIGN = 4096


def rgb565(r, g, b):
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | ((b & 0xF8) >> 3)


def make_tiles():
    """256 KB sprite/tile sheet: 128 tiles of 32x32 RGB565 pixels."""
    ntiles = 128
    out = bytearray(ntiles * 32 * 32 * 2)
    pos = 0
    for t in range(ntiles):
        r0 = (t * 37) & 0xFF
        g0 = (t * 73 + 40) & 0xFF
        b0 = (t * 113 + 80) & 0xFF
        for y in range(32):
            for x in range(32):
                border = (x == 0 or y == 0 or x == 31 or y == 31)
                diag = ((x ^ y) & 4) != 0
                if border:
                    px = rgb565(240, 240, 240)
                elif diag:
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
            if k == 0:  # sine
                v = math.sin(ph)
            elif k == 1:  # triangle
                p = i / n
                v = 4.0 * p if p < 0.25 else (2.0 - 4.0 * p if p < 0.75 else 4.0 * p - 4.0)
            elif k == 2:  # sawtooth (band-limited 8 harmonics)
                v = 0.0
                for h in range(1, 9):
                    v += ((-1) ** (h + 1)) * math.sin(h * ph) / h
                v *= 0.62
            elif k == 3:  # square (band-limited odd harmonics)
                v = 0.0
                for h in range(1, 16, 2):
                    v += math.sin(h * ph) / h
                v *= 0.78
            elif k == 4:  # drawbar organ
                v = 0.45 * math.sin(ph) + 0.30 * math.sin(2 * ph) + 0.18 * math.sin(4 * ph) + 0.07 * math.sin(6 * ph)
            elif k == 5:  # FM bass
                v = math.sin(ph + 1.5 * math.sin(2 * ph))
            elif k == 6:  # FM bell
                v = 0.6 * math.sin(ph + 0.9 * math.sin(3 * ph)) + 0.4 * math.sin(5 * ph)
            else:  # warm pad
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
        # Monotonic nonlinear thermistor-like curve in Q16.16
        x = i / float(n)
        y = 20.0 + 80.0 * x + 5.0 * math.sin(math.pi * x)
        struct.pack_into("<i", out, i * 4, int(round(y * 65536.0)))
    return bytes(out), n


def main():
    if len(sys.argv) < 2:
        print("Usage: mkapppack.py OUT.bin")
        return 2
    out_path = sys.argv[1]

    tiles, ntiles = make_tiles()
    waves, nwaves = make_wavetables()
    calib, ncalib = make_calib()

    entries = [
        ("tiles.rgb565", tiles, ntiles),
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
    struct.pack_into("<8sII", pack, 0, b"SMMUAPP1", len(entries), total)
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
