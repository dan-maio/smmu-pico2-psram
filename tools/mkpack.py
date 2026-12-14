#!/usr/bin/env python3
"""
mkpack.py - build the asset pack used by the scenario 2 demo.

The pack is a read-only image that lives in flash (or, on QEMU, in the
program image) and is mapped copy-on-write into the smmu window.

Layout (little-endian, every entry starts on a 4 KB boundary):

  0x000  char     magic[8]     "SMMUPACK"
  0x008  uint32   count
  0x00C  uint32   total        size of the whole pack in bytes
  0x010  entry    e[count]     32 bytes each:
           char   name[16]     NUL padded
           uint32 offset       from the start of the pack
           uint32 size         bytes
           uint32 crc32        zlib CRC-32 of the data
           uint32 param        entry specific (width for images, ...)

Usage: mkpack.py OUT.bin [--scale N]   (N divides the asset sizes; default 1)
"""

import math
import struct
import sys
import zlib

ALIGN = 4096


def sine_q15(n):
    out = bytearray()
    for i in range(n):
        v = int(round(math.sin(2 * math.pi * i / n) * 32767))
        out += struct.pack("<h", v)
    return bytes(out)


def gradient(w, h):
    out = bytearray(w * h)
    for y in range(h):
        for x in range(w):
            out[y * w + x] = (x * 255 // (w - 1) + y * 255 // (h - 1)) // 2
    return bytes(out)


def noise(n, seed=0x2545F491):
    out = bytearray()
    s = seed
    for _ in range(n // 4):
        s ^= (s << 13) & 0xFFFFFFFF
        s ^= s >> 17
        s ^= (s << 5) & 0xFFFFFFFF
        out += struct.pack("<I", s)
    return bytes(out)


def text(n):
    line = (b"The Cortex-M33 has no MMU; this text was read through a "
            b"software one, one emulated load at a time.\n")
    return (line * (n // len(line) + 1))[:n]


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    out = sys.argv[1]
    scale = 1
    if "--scale" in sys.argv:
        scale = int(sys.argv[sys.argv.index("--scale") + 1])

    w = 512 // scale
    entries = [
        ("sine.q15", sine_q15(65536 // scale), 65536 // scale),
        ("gradient.gray", gradient(w, w), w),
        ("noise.bin", noise(512 * 1024 // scale), 0),
        ("text.txt", text(64 * 1024 // scale), 0),
    ]

    header_size = 16 + 32 * len(entries)
    offset = (header_size + ALIGN - 1) // ALIGN * ALIGN
    dirs = []
    blobs = []
    for name, data, param in entries:
        dirs.append((name, offset, len(data), zlib.crc32(data), param))
        blobs.append((offset, data))
        offset = (offset + len(data) + ALIGN - 1) // ALIGN * ALIGN
    total = offset

    pack = bytearray(total)
    struct.pack_into("<8sII", pack, 0, b"SMMUPACK", len(entries), total)
    for i, (name, off, size, crc, param) in enumerate(dirs):
        struct.pack_into("<16sIIII", pack, 16 + 32 * i,
                         name.encode().ljust(16, b"\0"), off, size, crc,
                         param)
    for off, data in blobs:
        pack[off:off + len(data)] = data

    with open(out, "wb") as f:
        f.write(pack)
    for name, off, size, crc, param in dirs:
        print(f"  {name:16s} offset 0x{off:06x} size {size:7d} "
              f"crc 0x{crc:08x}")
    print(f"  total {total} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
