#!/usr/bin/env python3
"""seed-apps.py OUT [--max BYTES] [--sup NAME=FILE] [--sup-xip NAME=FILE] [FAT.NAME=FILE...]
-- write the C header the OS installs its apps from:
- `g_seed_<NAME>_bin[]`: the guest supervisor (not a file on the SD card);
- `g_seed_<NAME>_xip_bin[]`: its part that runs from flash (rv_sup), in
  section .rv_sup_xip;
- `g_seed_apps[]` / `g_seed_napps`: the apps written to the SD card at
  boot, name + bytes, in the order given.
--max: the largest seeded app file (CMake passes the 12 MB app store size;
cached code streams from FAT to flash, while the fallback without PSRAM
still needs the file in the SRAM pool); default 40959.
A library (.lib) is linked from its copy in the flash app store (made at
the first exec that looks at it) with streamed code/exports: at most
LIB_MAX bytes, as a seeded file is also in the OS image."""
import pathlib
import re
import sys

APP_MAX = 40959  # CMake passes --max: the 12 MB app store size (os_config.json)
LIB_MAX = 1048576  # 1 MB: linked from its flash copy; code/exports stream to a flash extent

def c_array(var, data):
    return (f"static const uint8_t {var}[{len(data)}] = {{ "
            + ", ".join(f"0x{b:02x}" for b in data) + " };")

args = sys.argv[2:]
if args[:1] == ["--max"]:
    APP_MAX = int(args[1])
    args = args[2:]
out = ["#pragma once", "#include <stdint.h>"]
if args[:1] == ["--sup"]:
    name, path = args[1].split("=", 1)
    out.append(c_array(f"g_seed_{name}_bin", pathlib.Path(path).read_bytes()))
    args = args[2:]
if args[:1] == ["--sup-xip"]:
    # rv_sup's flash part: linked for a fixed flash address, which the ARM
    # root's linker script gives this section (unix.ld, .rv_sup_xip).
    name, path = args[1].split("=", 1)
    data = pathlib.Path(path).read_bytes()
    out.append(f'__attribute__ ((section (".rv_sup_xip"), used)) '
               + c_array(f"g_seed_{name}_xip_bin", data))
    args = args[2:]

rows, seen = [], set()
for i, arg in enumerate(args):
    fat, path = arg.split("=", 1)
    # FAT32 long names (fat32.cpp: FAT32_NAME_MAX = 64 with the NUL).
    if not re.fullmatch(r"[A-Za-z0-9_\-]+(\.[A-Za-z0-9_\-]+)?", fat) or len(fat) > 63:
        sys.exit(f"seed-apps.py: '{fat}' ({path}) is not a name like myapp-arm.elf"
                 " (letters, digits, - and _, one dot, at most 63 characters)")
    if fat.lower() in seen or fat.upper() == "README.TXT":
        sys.exit(f"seed-apps.py: '{fat}' is given twice (or is README.TXT)")
    seen.add(fat.lower())
    data = pathlib.Path(path).read_bytes()
    lim, what = (LIB_MAX, "a library") if fat.lower().endswith(".lib") else (APP_MAX, "an app")
    if not 0 < len(data) <= lim:
        sys.exit(f"seed-apps.py: {path} is {len(data)} bytes; {what} is 1..{lim}")
    out.append(c_array(f"g_seed_app{i}", data))
    rows.append(f'  {{ "{fat}", g_seed_app{i}, sizeof (g_seed_app{i}) }},')

out += ["typedef struct { const char* name; const uint8_t* data; uint32_t size; } seed_app_t;",
        f"#define SEED_NAPPS {len(rows)}u",
        "/* The last row only keeps the array non-empty. */",
        "static const seed_app_t g_seed_apps[] = {", *rows, "  { 0, 0, 0u }", "};"]
pathlib.Path(sys.argv[1]).write_text("\n".join(out) + "\n")
