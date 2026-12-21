#!/usr/bin/env python3
"""
test-shell.py - Live UART0 automated test suite for the RP2350-UnixLite
                interactive shell (`rp2350-arm:/# ` / `rp2350-riscv:/# `).

Uses Python stdlib (os, termios, select) with zero external dependencies.
Drives the real RP2350-PiZero over /dev/ttyACM0 (115200 8N1) and verifies
every interactive command, FAT32 persistence, dynamic PIC execution,
dual-core concurrent spawn, 16 MiB new[]/delete[], backspace editing,
and unknown-command handling.

Usage:
  ./test-shell.py [/dev/ttyACM0]
"""

import os
import re
import select
import sys
import termios
import time


# The shell prompt is "rp2350-arm:/# " on the ARM root and "rp2350-riscv:/# "
# on the RISC-V root: match on the end they share.
PROMPT = ":/# "
# ls pauses after every 20 lines until RETURN (main.cpp, LS_MORE).
LS_MORE = "-- more: RETURN --"


def open_serial(dev: str, baud: int = termios.B115200) -> int:
    fd = os.open(dev, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    # Raw 115200 8N1, no echo, no flow control
    attrs[0] = 0
    attrs[1] = 0
    attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
    attrs[3] = 0
    attrs[4] = baud
    attrs[5] = baud
    attrs[6][termios.VMIN] = 0
    attrs[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    termios.tcflush(fd, termios.TCIOFLUSH)
    return fd


def read_until(fd: int, needle: str, timeout: float = 8.0, end_only: bool = False) -> str:
    buf = []
    more = 0  # ls pauses answered with RETURN
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        rem = max(0.05, deadline - time.monotonic())
        r, _, _ = select.select([fd], [], [], min(0.2, rem))
        if r:
            try:
                chunk = os.read(fd, 4096)
            except BlockingIOError:
                continue
            if chunk:
                text = chunk.decode("utf-8", errors="replace").replace("\r", "")
                buf.append(text)
                joined = "".join(buf)
                if joined.count(LS_MORE) > more:
                    more = joined.count(LS_MORE)
                    os.write(fd, b"\r")
                if end_only:
                    if joined.endswith(needle) and "\n" in joined:
                        return joined
                elif needle in joined:
                    return joined
    return "".join(buf)


def send_cmd(fd: int, cmd: str, timeout: float = 8.0, ctrl_c_after: float = 0.0) -> str:
    for ch in cmd:
        os.write(fd, ch.encode("ascii"))
        time.sleep(0.002)
    os.write(fd, b"\r")
    if ctrl_c_after > 0.0:
        time.sleep(ctrl_c_after)
        os.write(fd, b"\x03")
    return read_until(fd, PROMPT, timeout=timeout, end_only=True)


def send_cmd_until(fd: int, cmd: str, marker: str, timeout: float = 8.0) -> str:
    """Send a shell command and return as soon as MARKER appears.
    Unlike send_cmd(), do not wait for the prompt at the end: a continuously
    printing app can interleave its UART output after the shell prompt."""
    for ch in cmd:
        os.write(fd, ch.encode("ascii"))
        time.sleep(0.002)
    os.write(fd, b"\r")
    buf = []
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        rem = max(0.05, deadline - time.monotonic())
        r, _, _ = select.select([fd], [], [], min(0.2, rem))
        if r:
            try:
                chunk = os.read(fd, 4096)
            except BlockingIOError:
                continue
            if chunk:
                buf.append(chunk.decode("utf-8", errors="replace").replace("\r", ""))
                if marker in "".join(buf):
                    return "".join(buf)
    return "".join(buf)


def read_until_marker(fd: int, marker: str, timeout: float = 8.0) -> str:
    """Read app output until MARKER appears (no command sent)."""
    buf = []
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        rem = max(0.05, deadline - time.monotonic())
        r, _, _ = select.select([fd], [], [], min(0.2, rem))
        if r:
            try:
                chunk = os.read(fd, 4096)
            except BlockingIOError:
                continue
            if chunk:
                buf.append(chunk.decode("utf-8", errors="replace").replace("\r", ""))
                if marker in "".join(buf):
                    return "".join(buf)
    return "".join(buf)


def run_finite_app(fd: int, cmd: str, expect: str, timeout: float = 12.0) -> str:
    """Run an app, wait for its expected output (it may print after the
    prompt), let the UART settle, then resynchronise on the prompt."""
    out = send_cmd_until(fd, cmd, "started [", timeout=4.0)
    deadline = time.monotonic() + timeout
    while expect not in out and time.monotonic() < deadline:
        r, _, _ = select.select([fd], [], [], 0.1)
        if r:
            try:
                chunk = os.read(fd, 4096)
            except BlockingIOError:
                continue
            if chunk:
                out += chunk.decode("utf-8", errors="replace").replace("\r", "")
    quiet = time.monotonic() + 0.25
    while time.monotonic() < quiet:
        r, _, _ = select.select([fd], [], [], 0.05)
        if r:
            try:
                chunk = os.read(fd, 4096)
            except BlockingIOError:
                break
            if chunk:
                out += chunk.decode("utf-8", errors="replace").replace("\r", "")
                quiet = time.monotonic() + 0.25
    os.write(fd, b"\r")
    read_until(fd, PROMPT, timeout=3.0, end_only=True)
    return out


def main() -> int:
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    run_mat = "--mat" in sys.argv[1:]
    dev = args[0] if args else "/dev/ttyACM0"
    print(f"=== RP2350-UnixLite Live UART0 Shell Test ({dev} @ 115200 8N1) ===")

    fd = open_serial(dev)
    try:
        # Wait until the boot self-test is really quiet (like mux.py's idle
        # prompt wait): echoed "rp2350-arm:/# <cmd>" lines during the self-test
        # are not the live prompt, and sending commands into a running test
        # desynchronises the whole shell test.
        last_rx = time.monotonic()
        quiet_deadline = time.monotonic() + 300.0
        while time.monotonic() < quiet_deadline:
            r, _, _ = select.select([fd], [], [], 0.2)
            if r:
                try:
                    if os.read(fd, 4096):
                        last_rx = time.monotonic()
                except BlockingIOError:
                    pass
            elif time.monotonic() - last_rx >= 2.0:
                break
        os.write(fd, b"\r")
        boot = read_until(fd, PROMPT, timeout=4.0, end_only=True)
        if not boot.endswith(PROMPT):
            os.write(fd, b"\r")
            boot += read_until(fd, PROMPT, timeout=4.0, end_only=True)
        if not boot.endswith(PROMPT):
            print("FAIL: did not receive the shell prompt on UART0!")
            print("Captured:", repr(boot[-300:]))
            return 1
        print("[OK] Connected to the live shell prompt!\n")

        # The two-thread demo must run natively (a guest on Core 1 gets no
        # threads): smp-arm.elf on the ARM root, smp-riscv.elf on the RISC-V root.
        smp = "smp-riscv.elf" if "rp2350-riscv" in boot else "smp-arm.elf"
        smp_mat_cpp = "smp_mat_cpp_rv.elf" if "rp2350-riscv" in boot else "smp_mat_cpp_arm.elf"

        tests = [
            ("help", "Commands:", "help lists commands"),
            ("uname", "RP2350-UnixLite", "uname identifies 2-core SMP OS"),
            ("echo Hello_Interactive_Shell!", "Hello_Interactive_Shell!", "echo prints args"),
            ("ls", "hello-arm.elf", "ls shows FAT32 PIC binaries"),
            ("write SH.TXT Interactive_FAT32_Test_OK!", "wrote 26 bytes", "write creates /SH.TXT on FAT32"),
            ("cat SH.TXT", "Interactive_FAT32_Test_OK!", "cat reads back /SH.TXT"),
            ("exec hello-arm.elf", "started [", "exec starts /hello-arm.elf in background & returns prompt"),
            # HELLO returns 0x100 + its ASID (0x121 for ASID 33); an error is
            # negative (exit 0xffff...), so "(exit 0x1" with 3 digits is success.
            ("wait", "hello-arm.elf  (exit 0x1", "wait reaps finished /hello-arm.elf cleanly"),
            ("cat HELLO.LOG", "OK", "cat verifies /HELLO.LOG written by PIC app"),
            (f"exec {smp}", "started [", f"exec starts /{smp} in background & returns prompt"),
            (f"kill {smp}", "cpus=0+1", f"kill {smp} stops dual-core app cleanly"),
            ("spawn prod-arm.elf cons-arm.elf", "spawned 2 app(s)", "spawn starts PROD + CONS in background"),
            ("shm", "0x6ff00000", "shm shows live 'ipc0' @ 0x6ff00000"),
            ("kill prod-arm.elf cons-arm.elf", "exit 0x6", "kill stops both prod-arm.elf and cons-arm.elf"),
            ("shm rm ipc0", "unlinked 'ipc0'", "shm rm ipc0 reclaims shared frames"),
            (f"spawn hello-arm.elf vmem-arm.elf {smp}", "spawned 3 app(s)", "spawn starts 3 concurrent apps in background"),
            ("kill all", "killed [", "kill all stops all running apps cleanly"),
            ("vtest", "vtest: 16 MiB new float[4M]/delete[] + 16 MiB .vram_bss: OK", "vtest passes 16 MiB new[]/delete[] + 16 MiB .vram_bss"),
            ("ps", "kernel/shell", "ps reports kernel/shell"),
            ("free", "re:\\b(\\d+)/\\1 frames", "free reports all SRAM frames free (N/N) & Soft-TLB stats"),
            ("rm SH.TXT", "removed /SH.TXT", "rm deletes /SH.TXT cleanly"),
            ("cat SH.TXT", "cannot open", "cat confirms /SH.TXT is gone"),
            ("notacmd", "unknown command", "unknown command handled cleanly"),
        ]

        # Commands that leave printing apps running can interleave their
        # output before/after the shell prompt, so wait for a unique shell
        # response marker instead of requiring the prompt at the chunk end.
        until_marker = {
            f"exec {smp}": "started [",
            "spawn prod-arm.elf cons-arm.elf": "spawned 2 app(s)",
            "shm": "IPC SHM Region:",
            f"spawn hello-arm.elf vmem-arm.elf {smp}": "spawned 3 app(s)",
        }
        passed = 0
        failed = 0
        has_huge = False
        have = set()
        for cmd, expect, desc in tests:
            if cmd.startswith("kill") or cmd == "shm":
                time.sleep(0.35)
            if cmd in until_marker:
                out = send_cmd_until(fd, cmd, until_marker[cmd])
                body = out
                found = (re.search(expect[3:], out) is not None) if expect.startswith("re:") else (expect in out)
                ok = found
            elif cmd == f"kill {smp}":
                out = send_cmd(fd, cmd, timeout=15.0)
                body = out[: out.rfind("\n") + 1] if out.endswith(PROMPT) else out
                found = (re.search(expect[3:], out) is not None) if expect.startswith("re:") else (expect in out)
                ok = (PROMPT in out) and found
            else:
                out = send_cmd(fd, cmd)
                if cmd == "ls":
                    if "huge-arm.elf" in out:
                        has_huge = True
                    for name in ("paged-arm.elf", "paged-riscv.elf",
                                 "paged-main-arm.elf", "paged-main-riscv.elf",
                                 "paged-overlay-arm.elf", "paged-overlay-riscv.elf",
                                 "paged-ovl-a-arm.elf", "paged-ovl-b-arm.elf",
                                 "paged-ovl-a-riscv.elf", "paged-ovl-b-riscv.elf"):
                        if name in out:
                            have.add(name)
                # Strip trailing prompt for clean display
                body = out[: out.rfind("\n") + 1] if out.endswith(PROMPT) else out
                # "re:..." is a regular expression; else a substring.
                found = (re.search(expect[3:], out) is not None) if expect.startswith("re:") else (expect in out)
                ok = (PROMPT in out) and found
            tag = "PASS" if ok else "FAIL"
            if ok:
                passed += 1
            else:
                failed += 1
            print(f"[{tag}] {cmd:28s} -> {desc}")
            for ln in body.strip().splitlines()[1:]:
                print(f"       {ln}")

        # Portable C++ shared-memory example: ARM producer, RISC-V consumer
        # loop until 'x' (or kill).  Plain-mode board test checks the loop
        # exchange and then kills the pair.
        out = send_cmd_until(
            fd,
            "spawn shm_cpp_prod-arm.elf shm_cpp_cons-riscv.elf",
            "spawned 2 app(s)",
            timeout=8.0,
        )
        if "[SHM-CPP PROD] reply kind=1: 'ok, received'" not in out:
            out += read_until_marker(
                fd, "[SHM-CPP PROD] reply kind=1: 'ok, received'", timeout=8.0
            )
        out += send_cmd(
            fd,
            "kill shm_cpp_prod-arm.elf shm_cpp_cons-riscv.elf",
            timeout=10.0,
        )
        ok = (
            "[SHM-CPP PROD] reply kind=1: 'ok, received'" in out
            and "[SHM-CPP CONS] sent reply 'ok, received'" in out
            and "[FAIL]" not in out
        )
        if ok:
            passed += 1
        else:
            failed += 1
        print(
            "[{}] spawn shm_cpp_prod-arm.elf + shm_cpp_cons-riscv.elf -> "
            "C++ SHM ARM->RISC-V loop reply 'ok, received'".format(
                "PASS" if ok else "FAIL"
            )
        )
        if not ok:
            for ln in out.replace("\r", "").strip().splitlines():
                print(f"       {ln}")

        # Consumer alone: its short timeout produces the negative reply in
        # its loop; kill it after the reply marker.
        out = send_cmd_until(
            fd,
            "exec shm_cpp_cons-riscv.elf 150",
            "started [",
            timeout=8.0,
        )
        if "sent reply '!ok, not received'" not in out:
            out += read_until_marker(fd, "sent reply '!ok, not received'", timeout=5.0)
        out += send_cmd(fd, "kill shm_cpp_cons-riscv.elf", timeout=8.0)
        ok = (
            "[SHM-CPP CONS] sent reply '!ok, not received'" in out
            and "[FAIL]" not in out
        )
        if ok:
            passed += 1
        else:
            failed += 1
        print(
            "[{}] exec shm_cpp_cons-riscv.elf 150 -> "
            "short timeout reply '!ok, not received' in loop".format(
                "PASS" if ok else "FAIL"
            )
        )
        if not ok:
            for ln in out.replace("\r", "").strip().splitlines():
                print(f"       {ln}")

        # Shared-library and multi-library test apps (tests/rp2350-unix-mixt/libs).
        # Each prints its check lines and ends with "<app>: 0 check(s) failed".
        app_tests = [
            ("sa-arm.elf", "shared C++ libraries shp/shq (ARM)"),
            ("sa-riscv.elf", "shared C++ libraries shp/shq (RISC-V)"),
            ("sb-arm.elf", "shared C++ shp + C shc (ARM)"),
            ("sb-riscv.elf", "shared C++ shp + C shc (RISC-V)"),
            ("sh-cppsh-arm.elf", "C++ library cppsh, new/delete/vtable (ARM)"),
            ("sh-cppsh-riscv.elf", "C++ library cppsh, new/delete/vtable (RISC-V)"),
            ("cb-arm.elf", "library cbk imports app + shared shc (ARM)"),
            ("cb-riscv.elf", "library cbk imports app + shared shc (RISC-V)"),
            ("shx-arm.elf", "SMMU fixed-VA shared shc, per-process state (ARM)"),
            ("shx-riscv.elf", "SMMU fixed-VA shared shc, per-process state (RISC-V)"),
            ("myl-fmif-myl1-myl2-arm.elf", "fmif + myl1 + myl2 constructors (ARM)"),
            ("myl-fmif-myl1-myl2-riscv.elf", "fmif + myl1 + myl2 constructors (RISC-V)"),
            ("pc-prov-cons-arm.elf", "cons -> prov library chain (ARM)"),
            ("pc-prov-cons-riscv.elf", "cons -> prov library chain (RISC-V)"),
        ]
        for app, desc in app_tests:
            expect = f"{app}: 0 check(s) failed"
            out = run_finite_app(fd, f"exec {app}", expect, timeout=30.0)
            ok = (expect in out) and ("[FAIL]" not in out)
            if ok:
                passed += 1
            else:
                failed += 1
            print(f"[{'PASS' if ok else 'FAIL'}] exec {app:28s} -> {desc}")
            if not ok:
                for ln in out.replace("\r", "").strip().splitlines():
                    print(f"       {ln}")

        # HUGE: an app bigger than the 256 KB PSRAM app area (code and file),
        # run through streamed relocation directly into flash XIP.  Its files
        # can be pushed to the card (huge/Makefile); skip when not present.
        for app in (("huge-arm.elf", "huge-riscv.elf") if has_huge else ()):
            out = run_finite_app(fd, f"exec {app}", "HUGE: 0 failed", timeout=90.0)
            ok = ("HUGE: 0 failed" in out) and ("[FAIL]" not in out)
            if ok:
                passed += 1
            else:
                failed += 1
            print(f"[{'PASS' if ok else 'FAIL'}] exec {app:28s} -> huge app (>256 KB code/file, streamed relocation to flash XIP)")
            if not ok:
                for ln in out.replace("\r", "").strip().splitlines():
                    print(f"       {ln}")

        # Optional code-VMEM paged fixtures (seed with --app): native and
        # cross-ISA guest runs, cached reuse, eviction limit/refill.
        paged_apps = [
            ("paged-arm.elf", "PAGED OK"),
            ("paged-riscv.elf", "PAGED OK"),
            ("paged-main-arm.elf", "PAGED MAIN OK"),
            ("paged-main-riscv.elf", "PAGED MAIN OK"),
        ]
        for app, expect in paged_apps:
            if app not in have:
                continue
            out = run_finite_app(fd, f"exec {app}", expect, timeout=30.0)
            ok = (expect in out) and ("[FAIL]" not in out)
            if ok:
                passed += 1
            else:
                failed += 1
            print(f"[{'PASS' if ok else 'FAIL'}] exec {app:28s} -> code-VMEM paged fixture ({expect})")
            if not ok:
                for ln in out.replace("\r", "").strip().splitlines():
                    print(f"       {ln}")
        # Optional Level-2A overlay fixtures: base app + two interchange-
        # able overlay images (logical code > the 16-page no-PSRAM arena / 128-page PSRAM arena).
        for arch, main_app, ovl_a, ovl_b in [
            ("arm", "paged-overlay-arm.elf", "paged-ovl-a-arm.elf", "paged-ovl-b-arm.elf"),
            ("riscv", "paged-overlay-riscv.elf", "paged-ovl-a-riscv.elf", "paged-ovl-b-riscv.elf"),
        ]:
            if not (main_app in have and ovl_a in have and ovl_b in have):
                continue
            out = run_finite_app(fd, f"exec {main_app}", "PAGED OVERLAY OK", timeout=30.0)
            ok = ("PAGED OVERLAY OK" in out) and ("[FAIL]" not in out)
            if ok:
                passed += 1
            else:
                failed += 1
            print(f"[{'PASS' if ok else 'FAIL'}] exec {main_app:28s} -> code-VMEM overlay window ({arch}: load A,B,reload A)")
            if not ok:
                for ln in out.replace("\r", "").strip().splitlines():
                    print(f"       {ln}")
        if "paged-main-arm.elf" in have or "paged-main-riscv.elf" in have:
            # Force LRU evictions on a multi-page app, then restore.
            send_cmd(fd, "code limit 4", timeout=8.0)
            app = "paged-main-arm.elf" if "paged-main-arm.elf" in have else "paged-main-riscv.elf"
            out = run_finite_app(fd, f"exec {app}", "PAGED MAIN OK", timeout=30.0)
            st = send_cmd(fd, "code", timeout=8.0)
            ok = ("PAGED MAIN OK" in out and "evictions 0" not in st
                  and "evictions" in st)
            send_cmd(fd, "code limit 0", timeout=8.0)
            if ok:
                passed += 1
            else:
                failed += 1
            print(f"[{'PASS' if ok else 'FAIL'}] code limit 4                -> code-VMEM LRU eviction/refill")
            # A running paged app can be killed cleanly; its arena span and
            # backing are released (the fixture's 'wait' mode sleeps until
            # sys_should_stop()).
            app = "paged-main-arm.elf" if "paged-main-arm.elf" in have else "paged-main-riscv.elf"
            out = send_cmd_until(fd, f"exec {app} wait", "PAGED WAIT", timeout=10.0)
            out += send_cmd(fd, f"kill {app}", timeout=12.0)
            ok = ("PAGED WAIT" in out and "killed" in out and "[FAIL]" not in out)
            st = send_cmd(fd, "code", timeout=8.0)
            m = re.search(r"Code Arena : (\d+) pages.*?free (\d+) stubbed 0 resident 0", st)
            ok = ok and m is not None and m.group(1) == m.group(2)
            if ok:
                passed += 1
            else:
                failed += 1
            print(f"[{'PASS' if ok else 'FAIL'}] paged kill/exit             -> code-VMEM kill frees span/backing")
            if not ok:
                for ln in out.replace("\r", "").strip().splitlines():
                    print(f"       {ln}")

        # Two different apps use the same globally shared fixed-VA library
        # (`shc`) concurrently: cb (per-app cbk + shc) and shx (shc).  Each
        # process maps the same fixed VA in its own address space and must
        # keep fresh private state.
        for a, b in [("cb-arm.elf", "shx-arm.elf"), ("cb-riscv.elf", "shx-riscv.elf")]:
            out = send_cmd_until(fd, f"spawn {a} {b}", "spawned 2 app(s)", timeout=8.0)
            ma = f"{a}: 0 check(s) failed"
            mb = f"{b}: 0 check(s) failed"
            # Both apps print after the spawn prompt/output; wait for both
            # completion markers before sending the next command.
            deadline = time.monotonic() + 30.0
            while (ma not in out or mb not in out) and time.monotonic() < deadline:
                r, _, _ = select.select([fd], [], [], 0.2)
                if r:
                    try:
                        chunk = os.read(fd, 4096)
                    except BlockingIOError:
                        continue
                    if chunk:
                        out += chunk.decode("utf-8", errors="replace").replace("\r", "")
            out += send_cmd(fd, "wait", timeout=30.0)
            ok = (
                ma in out
                and mb in out
                and "[FAIL]" not in out
            )
            if ok:
                passed += 1
            else:
                failed += 1
            print(f"[{'PASS' if ok else 'FAIL'}] spawn {a} + {b} -> two different apps share fixed-VA shc")
            if not ok:
                for ln in out.replace("\r", "").strip().splitlines():
                    print(f"       {ln}")

        if run_mat:
            for app, expect, desc in [
                ("mat-arm.elf", "[MAT-ARM] done:", "1000x1000 block-LU float solver (ARM, SD swap)"),
                ("mat-riscv.elf", "[MAT-RV] done:", "1000x1000 SOR float solver (RISC-V, SD swap)"),
                (smp_mat_cpp, "[SMP-MAT] done:", "portable C++ 1000x1000 B=40 two-thread solver (native root)"),
            ]:
                out = run_finite_app(fd, f"exec {app}", expect, timeout=300.0)
                ok = (expect in out) and ("PASS" in out)
                if ok:
                    passed += 1
                else:
                    failed += 1
                    send_cmd(fd, "kill all", timeout=4.0)
                print(f"[{'PASS' if ok else 'FAIL'}] exec {app:28s} -> {desc}")

        # Test backspace editing: send "echX<BS>o Backspace_Works!"
        bs_cmd = "echX\x7fo Backspace_Works!"
        out = send_cmd(fd, bs_cmd)
        ok = (PROMPT in out) and ("Backspace_Works!" in out)
        if ok:
            passed += 1
            print("[PASS] backspace editing            -> 'echX<BS>o Backspace_Works!' executed cleanly")
        else:
            failed += 1
            print("[FAIL] backspace editing            -> unexpected output:", repr(out))

        # Test Left/Right arrow mid-line insert: "echo A_C" + Left + "B" -> "echo A_BC"
        arrow_cmd = "echo A_C\x1b[DB"
        out = send_cmd(fd, arrow_cmd)
        ok = (PROMPT in out) and ("A_BC" in out)
        if ok:
            passed += 1
            print("[PASS] Left-arrow mid-line insert   -> 'echo A_C<Left>B' printed 'A_BC'")
        else:
            failed += 1
            print("[FAIL] Left-arrow mid-line insert   -> unexpected output:", repr(out))

        # Test Up-arrow history recall: recalls previous "echo A_BC" command!
        out = send_cmd(fd, "\x1b[A")
        ok = (PROMPT in out) and ("A_BC" in out)
        if ok:
            passed += 1
            print("[PASS] Up-arrow history recall      -> '<Up><CR>' re-ran 'echo A_BC'")
        else:
            failed += 1
            print("[FAIL] Up-arrow history recall      -> unexpected output:", repr(out))

        print(f"\n=== Shell Test Summary: {passed} pass / {failed} fail ===")
        print("RESULT:", "PASS" if failed == 0 else "FAIL")
        return 0 if failed == 0 else 1
    finally:
        os.close(fd)


if __name__ == "__main__":
    sys.exit(main())
