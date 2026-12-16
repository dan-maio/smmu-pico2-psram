#!/usr/bin/env python3
"""seed-apps.py OUT NAME=FILE... -- write the C header the OS installs its
built-in apps from: one `static const uint8_t g_seed_<NAME>_bin[]` per file.
The same output as the inline python of the old Makefiles."""
import pathlib
import sys

out = ["#pragma once", "#include <stdint.h>"]
for arg in sys.argv[2:]:
    name, path = arg.split("=", 1)
    data = pathlib.Path(path).read_bytes()
    out.append(f"static const uint8_t g_seed_{name}_bin[{len(data)}] = {{ "
               + ", ".join(f"0x{b:02x}" for b in data) + " };")
pathlib.Path(sys.argv[1]).write_text("\n".join(out) + "\n")
