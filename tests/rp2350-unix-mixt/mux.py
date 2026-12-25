#!/usr/bin/env python3
"""
mux.py - Dynamic On-Demand Per-App Virtual Terminal Multiplexer for
         RP2350-UnixLite over UART0.

Completely decoupled from CPU count:
  - ch 0 (`tty0`)  -> Root Kernel / Shell (`rp2350-arm:/# ` / `rp2350-riscv:/# `) — always present
  - ch 1..8        -> Dynamically allocated ONLY to apps that actually open a
                      terminal (call sys->puts/put_hex/put_dec), regardless of
                      how many threads or CPUs they run on!
  - Headless apps  -> Open ZERO terminals / panes!

Wire framing (ASCII-safe, atomic per uart::write() under RP2350 SIO spinlock):
  TX (Board -> Host):
    \\x1eO<ch><pid>:<name>\\x1f   -> Open dynamic app PTY <ch> for <name> (pid)
    \\x1e<ch><payload>\\x1f        -> Output bytes for ch 0 (root) or ch 1..8 (app)
    \\x1eC<ch>[K:]<exit_hex>\\x1f  -> Close dynamic app PTY <ch> (K: closes window)
  RX (Host -> Board):
    plain bytes                   -> Keyboard input for Root Shell (ch 0)
    \\x1eI<ch><bytes>\\x1f         -> Keyboard input for App PTY <ch> (1..8)

Modes:
  ./mux.py [/dev/ttyACM0]                  # Dynamic split-screen TUI (Ctrl-W/F2/click focus; PgUp/PgDn/wheel scroll each pane!)
  ./mux.py --pty [--slots N] [/dev/ttyACM0]# Bidirectional Linux PTYs (/tmp/rp2350-root + tty1..N)
  ./mux.py --test [/dev/ttyACM0]           # Automated PTY + SHM + keyboard + kill hardware test
"""

import base64
import curses
import fcntl
import locale
import os
import pty
import re
import select
import shutil
import signal
import subprocess
import sys
import termios
import time

RS = 0x1E
US = 0x1F
# The shell prompt is "rp2350-arm:/# " on the ARM root and "rp2350-riscv:/# "
# on the RISC-V root: match on the end they share.
PROMPT = ":/# "
SHELL_PROMPT = "rp2350:/# "  # replaced by the prompt the board really shows
CSI_RE = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")


class MuxParser:
    """Streaming decoder yielding events:
      ('data', ch, bytes)
      ('open', ch, 'pid:name')
      ('close', ch, '0x...')
    """

    def __init__(self) -> None:
        self.state = 0  # 0=outside, 1=first byte after RS, 2=ch after O/C, 3=payload
        self.kind = "data"
        self.ch = 0
        self.buf = bytearray()

    def feed(self, data: bytes) -> list[tuple[str, int, object]]:
        out: list[tuple[str, int, object]] = []
        plain = bytearray()

        def flush_plain() -> None:
            if plain:
                out.append(("data", 0, bytes(plain)))
                plain.clear()

        for b in data:
            if self.state == 0:
                if b == RS:
                    flush_plain()
                    self.state = 1
                else:
                    plain.append(b)
            elif self.state == 1:
                if b == ord("O"):
                    self.kind = "open"
                    self.state = 2
                elif b == ord("C"):
                    self.kind = "close"
                    self.state = 2
                elif ord("0") <= b <= ord("9"):
                    self.kind = "data"
                    self.ch = b - ord("0")
                    self.buf.clear()
                    self.state = 3
                elif b == RS:
                    self.state = 1
                else:
                    self.state = 0
            elif self.state == 2:
                if ord("0") <= b <= ord("9"):
                    self.ch = b - ord("0")
                    self.buf.clear()
                    self.state = 3
                elif b == RS:
                    self.state = 1
                else:
                    self.state = 0
            else:  # state == 3
                if b == US:
                    if self.kind == "data":
                        if self.buf:
                            out.append(("data", self.ch, bytes(self.buf)))
                    else:
                        out.append(
                            (self.kind, self.ch, self.buf.decode("utf-8", errors="replace"))
                        )
                    self.buf.clear()
                    self.state = 0
                elif b == RS:
                    if self.kind == "data" and self.buf:
                        out.append(("data", self.ch, bytes(self.buf)))
                    self.buf.clear()
                    self.state = 1
                else:
                    self.buf.append(b)

        flush_plain()
        return out


def open_serial(dev: str) -> int:
    try:
        fd = os.open(dev, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        fcntl.ioctl(fd, termios.TIOCEXCL)
    except OSError as e:
        sys.stderr.write(
            f"ERROR: cannot exclusively open {dev}: {e} (another terminal open?)\n"
        )
        sys.exit(1)
    # Bounce baud 9600 -> 115200 so Linux cdc_acm sends SET_LINE_CODING to the
    # XV-Link probe, resetting its internal 1 KB UART-RX ring buffer (clears any
    # overflow lag from earlier boots when /dev/ttyACMx was closed).
    for baud in (termios.B9600, termios.B115200):
        attrs = termios.tcgetattr(fd)
        attrs[0] = 0
        attrs[1] = 0
        attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL | baud
        attrs[3] = 0
        attrs[4] = baud
        attrs[5] = baud
        attrs[6][termios.VMIN] = 0
        attrs[6][termios.VTIME] = 0
        termios.tcsetattr(fd, termios.TCSANOW, attrs)
        time.sleep(0.03)
    termios.tcflush(fd, termios.TCIOFLUSH)
    return fd


def drain_serial(fd: int, quiet_s: float = 0.25, max_s: float = 3.0) -> None:
    end = time.monotonic() + max_s
    while time.monotonic() < end:
        r, _, _ = select.select([fd], [], [], quiet_s)
        if not r:
            break
        try:
            os.read(fd, 4096)
        except BlockingIOError:
            break


def write_slow(fd: int, text: str) -> None:
    for ch in text:
        os.write(fd, ch.encode("ascii"))
        time.sleep(0.002)


def send_window_input(fd: int, ch: int, data: bytes) -> None:
    """Send keyboard input bytes to Root (ch 0) or a specific App window (ch 1..8)."""
    clean = bytes(b for b in data if b not in (RS, US))
    if not clean:
        return
    if ch == 0:
        os.write(fd, clean)
    else:
        frame = bytes([RS, ord("I"), ord("0") + (ch & 0xF)]) + clean + bytes([US])
        os.write(fd, frame)


def read_mux_until(
    fd: int,
    parser: MuxParser,
    needle: str,
    timeout: float = 12.0,
    end_only: bool = False,
) -> tuple[dict[int, str], list[tuple[int, str]], list[tuple[int, str]]]:
    ch_text: dict[int, str] = {0: ""}
    opened: list[tuple[int, str]] = []
    closed: list[tuple[int, str]] = []
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        rem = max(0.05, deadline - time.monotonic())
        r, _, _ = select.select([fd], [], [], min(0.15, rem))
        if not r:
            continue
        try:
            raw = os.read(fd, 4096)
        except BlockingIOError:
            continue
        if not raw:
            continue
        for kind, ch, payload in parser.feed(raw):
            if kind == "open":
                opened.append((ch, str(payload)))
            elif kind == "close":
                closed.append((ch, str(payload)))
            else:
                txt = bytes(payload).decode("utf-8", errors="replace").replace("\r", "")
                ch_text[ch] = ch_text.get(ch, "") + txt
        t0 = ch_text[0]
        if end_only:
            if t0.endswith(needle) and "\n" in t0:
                return ch_text, opened, closed
        elif needle in t0:
            return ch_text, opened, closed
    return ch_text, opened, closed


def exit_ok(out: str, app: str, base: int) -> bool:
    """Did APP end with its success code, BASE + its ASID? The ASID grows with
    every process since boot, so the code has no fixed first digit."""
    m = re.search(r"asid=(\d+)\s*\]\s+" + re.escape(app) + r"\s+\(exit 0x([0-9a-f]+)\)", out)
    return m is not None and int(m.group(2), 16) == base + int(m.group(1))


def wait_for_idle_prompt(fd: int, parser: MuxParser, timeout: float = 600.0,
                         quiet_s: float = 2.0) -> bool:
    """Wait until the board sits at the shell prompt.

    Right after a flash the kernel runs its boot self-test, which
    itself prints "rp2350-arm:/# <cmd>" lines; a USB packet can end right after
    the prompt, so a prompt at the end of a read is not enough. The real
    prompt is followed by silence (the shell waits for input): accept it only
    after quiet_s of no output. Press Enter only after quiet_s of silence, so
    nothing is queued into the shell while the self-test runs.
    """
    deadline = time.monotonic() + timeout
    tail = ""
    last_rx = time.monotonic()
    while time.monotonic() < deadline:
        r, _, _ = select.select([fd], [], [], 0.1)
        if r:
            try:
                raw = os.read(fd, 4096)
            except BlockingIOError:
                raw = b""
            if raw:
                last_rx = time.monotonic()
                for kind, ch, payload in parser.feed(raw):
                    if kind == "data" and ch == 0:
                        txt = bytes(payload).decode("utf-8", errors="replace")
                        tail = (tail + txt.replace("\r", ""))[-512:]
                        if "FATAL:" in tail:
                            for line in tail.splitlines():
                                if "FATAL:" in line:
                                    sys.stderr.write(f"ERROR (board): {line.strip()}\n")
                            return False
                continue
        if time.monotonic() - last_rx >= quiet_s:
            if tail.endswith(PROMPT):
                global SHELL_PROMPT
                last = CSI_RE.sub("", tail.rsplit("\n", 1)[-1])
                if last.startswith("rp2350"):
                    SHELL_PROMPT = last  # the board's real prompt, e.g. "rp2350-arm:/# "
                return True
            os.write(fd, b"\r")
            last_rx = time.monotonic()
    return False


def enter_mux_mode(fd: int, parser: MuxParser) -> bool:
    sys.stderr.write("==> Waiting for the rp2350 shell prompt (boot self-test runs first)...\n")
    drain_serial(fd)
    if not wait_for_idle_prompt(fd, parser):
        return False
    write_slow(fd, "mux on\r")
    res, _, _ = read_mux_until(fd, parser, "mux: ON", timeout=4.0)
    if "mux: ON" not in res[0]:
        return False
    read_mux_until(fd, parser, PROMPT, timeout=2.0, end_only=True)
    return True


def leave_mux_mode(fd: int) -> None:
    try:
        os.write(fd, b"\x03")
        time.sleep(0.03)
        write_slow(fd, "mux off\r")
        time.sleep(0.15)
        drain_serial(fd, quiet_s=0.1, max_s=0.3)
    except OSError:
        pass


# ---------------------------------------------------------------------------
# Mode 1: Automated Hardware Verification (`--test`)
# ---------------------------------------------------------------------------


def collect_mux_for(
    fd: int,
    parser: MuxParser,
    duration_s: float,
) -> tuple[dict[int, str], list[tuple[int, str]], list[tuple[int, str]]]:
    """Collect multiplexed UART frames for duration_s while background apps run."""
    ch_text: dict[int, str] = {0: ""}
    opened: list[tuple[int, str]] = []
    closed: list[tuple[int, str]] = []
    end = time.monotonic() + duration_s
    while time.monotonic() < end:
        rem = max(0.02, end - time.monotonic())
        r, _, _ = select.select([fd], [], [], min(0.1, rem))
        if not r:
            continue
        try:
            raw = os.read(fd, 4096)
        except BlockingIOError:
            continue
        if not raw:
            continue
        for kind, ch, payload in parser.feed(raw):
            if kind == "open":
                opened.append((ch, str(payload)))
            elif kind == "close":
                closed.append((ch, str(payload)))
            else:
                txt = bytes(payload).decode("utf-8", errors="replace").replace("\r", "")
                ch_text[ch] = ch_text.get(ch, "") + txt
    return ch_text, opened, closed


def merge_mux(
    *parts: tuple[dict[int, str], list[tuple[int, str]], list[tuple[int, str]]]
) -> tuple[dict[int, str], list[tuple[int, str]], list[tuple[int, str]]]:
    ch_text: dict[int, str] = {0: ""}
    opened: list[tuple[int, str]] = []
    closed: list[tuple[int, str]] = []
    for ct, op, cl in parts:
        for k, v in ct.items():
            ch_text[k] = ch_text.get(k, "") + v
        opened.extend(op)
        closed.extend(cl)
    return ch_text, opened, closed


def run_test(dev: str) -> int:
    print(f"=== RP2350-UnixLite Non-Blocking Spawn + Kill + Dynamic PTY Test ({dev}) ===")
    fd = open_serial(dev)
    parser = MuxParser()
    passed = 0
    failed = 0

    def chk(cond: bool, name: str, detail: str = "") -> None:
        nonlocal passed, failed
        if cond:
            passed += 1
            print(f"[PASS] {name}")
        else:
            failed += 1
            print(f"[FAIL] {name}" + (f" -> {detail}" if detail else ""))

    try:
        ok = enter_mux_mode(fd, parser)
        chk(ok, "enter dynamic mux mode (`mux on`) on ch 0 (root)")
        if not ok:
            return 1

        # The two-thread demo must run natively (a guest on Core 1 gets no
        # threads): smp-arm.elf on the ARM root, smp-riscv.elf on the RISC-V root.
        rv = "riscv" in SHELL_PROMPT
        smp = "smp-riscv.elf" if rv else "smp-arm.elf"
        smp_tag = "SMP-RV" if rv else "SMPAPP"
        smp_base = 0xE00 if rv else 0x400  # its exit code: this + its ASID

        # Test 1: Non-blocking `exec <smp>` -> prompt returns immediately, then `kill <smp>`!
        write_slow(fd, f"exec {smp}\r")
        r1a = read_mux_until(fd, parser, PROMPT, timeout=4.0, end_only=True)
        chk("started [" in r1a[0][0], f"exec {smp} returned prompt immediately!", repr(r1a[0][0]))
        r1b = collect_mux_for(fd, parser, 0.5)
        write_slow(fd, "ps\r")
        r1p = read_mux_until(fd, parser, PROMPT, timeout=4.0, end_only=True)
        chk(smp in r1p[0][0], f"ps shows {smp} running live while prompt is active!", repr(r1p[0][0]))
        write_slow(fd, f"kill {smp}\r")
        r1k = read_mux_until(fd, parser, PROMPT, timeout=6.0, end_only=True)
        r1, op1, cl1 = merge_mux(r1a, r1b, r1p, r1k)
        m_asid = re.search(r"asid=(\d+)", r1k[0][0])
        smp_rc = f"0x{smp_base + (int(m_asid.group(1)) if m_asid else 0):x}"
        chk("killed [" in r1k[0][0] and "cpus=0+1" in r1k[0][0] and exit_ok(r1k[0][0], smp, smp_base),
            f"kill {smp} stopped dual-core app cleanly (`cpus=0+1`, `exit {smp_rc}`)", repr(r1k[0][0]))
        chk(len(op1) == 1 and op1[0][0] == 1 and smp in op1[0][1],
            f"dynamically opened ONLY tty1 for {smp}", repr(op1))
        chk(len(cl1) == 1 and cl1[0][0] == 1 and f"K:{smp_rc}" in cl1[0][1],
            f"dynamically closed & dismissed tty1 window on `kill {smp}`", repr(cl1))
        chk("iter=0" in r1.get(1, "") and "iter=1" in r1.get(1, "")
            and f"[{smp_tag}] t0+t1 8MB OK" in r1.get(1, ""),
            "tty1 captured live infinite-loop iterations (iter=0, iter=1) + 8MB OK", repr(r1.get(1, "")))
        chk(f"[{smp_tag} t0]" not in r1[0] and 2 not in r1,
            "root (ch 0) stayed clean & no unused PTYs opened", repr(list(r1.keys())))

        # Test 2: Non-blocking `spawn prod-arm.elf cons-arm.elf` -> `shm` (REFS=2 LIVE!) -> `kill prod-arm.elf cons-arm.elf`!
        write_slow(fd, "spawn prod-arm.elf cons-arm.elf\r")
        ri1 = read_mux_until(fd, parser, PROMPT, timeout=4.0, end_only=True)
        chk("spawned 2 app(s)" in ri1[0][0], "spawn prod-arm.elf cons-arm.elf returned prompt immediately!", repr(ri1[0][0]))
        ri2 = collect_mux_for(fd, parser, 0.5)
        write_slow(fd, "shm\r")
        ri_shm = read_mux_until(fd, parser, PROMPT, timeout=4.0, end_only=True)
        chk("ipc0" in ri_shm[0][0] and "0x6ff00000" in ri_shm[0][0] and "64 KB" in ri_shm[0][0],
            "shm shows live 'ipc0' @ 0x6ff00000 (64 KB) while apps run!", repr(ri_shm[0][0]))
        write_slow(fd, "kill prod-arm.elf cons-arm.elf\r")
        ri_k = read_mux_until(fd, parser, PROMPT, timeout=6.0, end_only=True)
        r_ipc, op_ipc, _ = merge_mux(ri1, ri2, ri_shm, ri_k)
        chk(exit_ok(ri_k[0][0], "prod-arm.elf", 0x500) and exit_ok(ri_k[0][0], "cons-arm.elf", 0x600),
            "kill prod-arm.elf cons-arm.elf stopped both IPC apps in one command", repr(ri_k[0][0]))
        ipc_by = {info.split(":", 1)[1]: ch for ch, info in op_ipc if ":" in info}
        p_ch = ipc_by.get("prod-arm.elf", -1)
        c_ch = ipc_by.get("cons-arm.elf", -1)
        chk("[PROD] iter=0" in r_ipc.get(p_ch, "") and "0x6ff00000" in r_ipc.get(p_ch, ""),
            f"prod-arm.elf dynamic tty{p_ch} published to 0x6ff00000", repr(r_ipc.get(p_ch, "")))
        chk("[CONS] iter=0" in r_ipc.get(c_ch, "") and "OK" in r_ipc.get(c_ch, "")
            and "FA" not in r_ipc.get(c_ch, ""),
            f"cons-arm.elf dynamic tty{c_ch} verified IPC frames OK", repr(r_ipc.get(c_ch, "")))

        write_slow(fd, "shm rm ipc0\r")
        r_rm, _, _ = read_mux_until(fd, parser, PROMPT, timeout=4.0, end_only=True)
        chk("unlinked 'ipc0'" in r_rm[0], "shm rm ipc0 unlinked cleanly", repr(r_rm[0]))

        # Test 2b: Headless quiet-arm.elf opens ZERO app PTYs while writing /XXX.TXT ("done!")!
        write_slow(fd, "exec quiet-arm.elf\r")
        rq1 = read_mux_until(fd, parser, PROMPT, timeout=4.0, end_only=True)
        write_slow(fd, "wait\r")
        rq2 = read_mux_until(fd, parser, PROMPT, timeout=4.0, end_only=True)
        write_slow(fd, "cat XXX.TXT\r")
        rq3 = read_mux_until(fd, parser, PROMPT, timeout=4.0, end_only=True)
        rq, op_q, cl_q = merge_mux(rq1, rq2, rq3)
        chk(len(op_q) == 0 and len(cl_q) == 0 and "done!" in rq3[0][0],
            "headless quiet-arm.elf opened ZERO windows/PTYs and wrote 'done!' to /XXX.TXT",
            f"open={op_q} cat={rq3[0][0]!r}")

        # Test 2c: Interactive keyboard input into case-arm.elf window (`tty1`)!
        write_slow(fd, "exec case-arm.elf\r")
        rc1 = read_mux_until(fd, parser, PROMPT, timeout=4.0, end_only=True)
        rc2 = collect_mux_for(fd, parser, 0.15)
        send_window_input(fd, 1, b"Hello_RP2350!\r")
        rc3 = collect_mux_for(fd, parser, 0.25)
        write_slow(fd, "kill case-arm.elf\r")
        rc4 = read_mux_until(fd, parser, PROMPT, timeout=4.0, end_only=True)
        rc_all, op_c, cl_c = merge_mux(rc1, rc2, rc3, rc4)
        chk("hELLO_rp2350!" in rc_all.get(1, "") and "hELLO_rp2350!" not in rc_all[0],
            "case-arm.elf received tty1 keyboard input ('Hello_RP2350!') -> printed 'hELLO_rp2350!'",
            repr(rc_all.get(1, "")))
        chk(len(cl_c) == 1 and "K:0x8" in cl_c[0][1],
            "kill case-arm.elf closed tty1 window cleanly", repr(cl_c))

        # Test 3: 3 simultaneous apps -> 3 dynamic PTYs -> `kill all`!
        write_slow(fd, f"spawn hello-arm.elf vmem-arm.elf {smp}\r")
        r2a = read_mux_until(fd, parser, PROMPT, timeout=5.0, end_only=True)
        r2b = collect_mux_for(fd, parser, 0.7)
        write_slow(fd, "kill all\r")
        r2k = read_mux_until(fd, parser, PROMPT, timeout=6.0, end_only=True)
        r2, op2, cl2 = merge_mux(r2a, r2b, r2k)
        # Each app opens its window with its first line and closes it when
        # it ends. A quick app (HELLO) may end before a later one prints, and
        # its channel is then reused (on the RISC-V root both guests share
        # Core 1): check one window per app, that all were closed, and that
        # no app ended with an error (a negative exit, 0xffff...).
        opened_apps = sorted(name.split(":", 1)[-1] for _, name in op2)
        chk(opened_apps == sorted(["hello-arm.elf", "vmem-arm.elf", smp]) and len(cl2) == 3
            and all(ch in (1, 2, 3) for ch, _ in op2 + cl2)
            and not any("0xffff" in code for _, code in cl2),  # no app failed
            "3 concurrent apps dynamically opened & closed a window each (tty1..tty3)",
            f"open={op2} close={cl2}")

        write_slow(fd, "free\r")
        r3, _, _ = read_mux_until(fd, parser, PROMPT, timeout=6.0, end_only=True)
        # Every frame of the SRAM arena free (N/N: 85 on the ARM root, 73
        # on the RISC-V root; docs/dynamic_design.md 5.1).
        chk(re.search(r"\b(\d+)/\1 frames", r3[0]) is not None and "0 err" in r3[0],
            "free confirms all SRAM frames free (N/N) & 0 SD errors", repr(r3[0]))

        print(f"\n=== Dynamic PTY + Kill + SHM Test Summary: {passed} pass / {failed} fail ===")
        print("RESULT:", "PASS" if failed == 0 else "FAIL")
        return 0 if failed == 0 else 1
    finally:
        leave_mux_mode(fd)
        os.close(fd)


# ---------------------------------------------------------------------------
# Mode 2: Dynamic Real Linux Pseudo-Terminals (`--pty`)
# ---------------------------------------------------------------------------


def make_raw_pty(link_path: str) -> tuple[int, int]:
    mfd, sfd = pty.openpty()
    attrs = termios.tcgetattr(sfd)
    attrs[0] = 0
    attrs[1] = 0
    attrs[3] = 0
    termios.tcsetattr(sfd, termios.TCSANOW, attrs)
    fl = fcntl.fcntl(mfd, fcntl.F_GETFL)
    fcntl.fcntl(mfd, fcntl.F_SETFL, fl | os.O_NONBLOCK)
    sname = os.ttyname(sfd)
    try:
        os.unlink(link_path)
    except FileNotFoundError:
        pass
    os.symlink(sname, link_path)
    return mfd, sfd


def run_pty(dev: str, pre_slots: int = 0) -> int:
    masters: dict[int, int] = {}
    slaves: dict[int, int] = {}
    created_links: list[str] = []

    fd = open_serial(dev)
    parser = MuxParser()
    stop = False

    def on_sig(_sig, _frame) -> None:
        nonlocal stop
        stop = True

    signal.signal(signal.SIGINT, on_sig)
    signal.signal(signal.SIGTERM, on_sig)

    def ensure_app_pty(ch: int) -> int:
        if ch in masters:
            return masters[ch]
        link = f"/tmp/rp2350-tty{ch}"
        mfd, sfd = make_raw_pty(link)
        masters[ch] = mfd
        slaves[ch] = sfd
        created_links.append(link)
        return mfd

    try:
        if not enter_mux_mode(fd, parser):
            sys.stderr.write("ERROR: failed to enter mux mode on board\n")
            return 1

        # Always create Root Shell PTY (/tmp/rp2350-root + alias /tmp/rp2350-shell)
        m0, s0 = make_raw_pty("/tmp/rp2350-root")
        masters[0] = m0
        slaves[0] = s0
        created_links.append("/tmp/rp2350-root")
        try:
            os.unlink("/tmp/rp2350-shell")
        except FileNotFoundError:
            pass
        os.symlink(os.ttyname(s0), "/tmp/rp2350-shell")
        created_links.append("/tmp/rp2350-shell")

        for ch in range(1, pre_slots + 1):
            ensure_app_pty(ch)

        print("==> RP2350-UnixLite Bidirectional Dynamic Linux PTY Bridge active!")
        print("      Root Shell : screen /tmp/rp2350-root   (alias: /tmp/rp2350-shell)")
        if pre_slots > 0:
            for ch in range(1, pre_slots + 1):
                print(f"      App PTY {ch}  : screen /tmp/rp2350-tty{ch}  (or: cat /tmp/rp2350-tty{ch})")
        else:
            print("      App PTYs   : created ON DEMAND at /tmp/rp2350-tty<N> (bidirectional keyboard + output!)")
            print("                   (Tip: pass `--slots 4` to pre-create tty1..tty4 before running apps)")
        print("==> Press Ctrl-C here to cleanly disable mux mode and exit.\n")
        sys.stdout.flush()

        os.write(masters[0], SHELL_PROMPT.encode("ascii"))

        while not stop:
            watch = [fd] + list(masters.values())
            r, _, _ = select.select(watch, [], [], 0.15)
            if fd in r:
                try:
                    raw = os.read(fd, 4096)
                except BlockingIOError:
                    raw = b""
                if raw:
                    for kind, ch, payload in parser.feed(raw):
                        if kind == "open" and ch > 0:
                            m = ensure_app_pty(ch)
                            banner = f"\r\n--- [OPEN tty{ch}: {payload}] ---\r\n"
                            print(f"[PTY] opened /tmp/rp2350-tty{ch} -> {payload}")
                            sys.stdout.flush()
                            try:
                                os.write(m, banner.encode("utf-8"))
                            except OSError:
                                pass
                        elif kind == "close" and ch > 0:
                            info_s = str(payload)
                            killed = info_s.startswith("K:")
                            code_s = info_s[2:] if killed else info_s
                            m = masters.get(ch)
                            print(
                                f"[PTY] {'killed & closed' if killed else 'closed'} /tmp/rp2350-tty{ch} (exit {code_s})"
                            )
                            sys.stdout.flush()
                            if m is not None:
                                try:
                                    os.write(m, f"--- [EXIT {code_s}] ---\r\n".encode("utf-8"))
                                except OSError:
                                    pass
                            if killed and ch > pre_slots and ch in masters:
                                os.close(masters.pop(ch))
                                os.close(slaves.pop(ch))
                                link = f"/tmp/rp2350-tty{ch}"
                                try:
                                    os.unlink(link)
                                except OSError:
                                    pass
                                if link in created_links:
                                    created_links.remove(link)
                        elif kind == "data":
                            m = masters[0] if ch == 0 else ensure_app_pty(ch)
                            try:
                                os.write(m, bytes(payload))
                            except OSError:
                                pass
            for ch, mfd in list(masters.items()):
                if mfd in r:
                    try:
                        inp = os.read(mfd, 256)
                    except BlockingIOError:
                        inp = b""
                    if inp:
                        send_window_input(fd, ch, inp)
        return 0
    finally:
        leave_mux_mode(fd)
        os.close(fd)
        for ch in list(masters):
            os.close(masters[ch])
            os.close(slaves[ch])
        for link in created_links:
            try:
                os.unlink(link)
            except OSError:
                pass
        print("\n==> Dynamic PTY bridge stopped & mux mode disabled.")


# ---------------------------------------------------------------------------
# Mode 3: Dynamic Split-Screen Curses TUI (Root + N on-demand app panes!)
# ---------------------------------------------------------------------------


class PaneBuf:
    """Line-oriented scrollback buffer with basic VT100 line-edit handling."""

    def __init__(self, title: str = "", max_lines: int = 500) -> None:
        self.title = title
        self.alive = True
        self.lines: list[str] = [""]
        self.cur_col = 0
        self.max_lines = max_lines
        # Per-pane scrollback: visual rows scrolled up from the live tail
        # (0 = follow new output; >0 = viewing history, output stays anchored).
        self.scroll = 0
        self.max_scroll = 0

    def clear(self) -> None:
        self.lines = [""]
        self.cur_col = 0
        self.scroll = 0
        self.max_scroll = 0

    def feed(self, text: str) -> None:
        i = 0
        n = len(text)
        while i < n:
            c = text[i]
            if c == "\x1b" and i + 1 < n and text[i + 1] == "[":
                j = i + 2
                while j < n and not ("@" <= text[j] <= "~"):
                    j += 1
                if j < n:
                    code = text[j]
                    param = text[i + 2 : j]
                    if code == "K":
                        self.lines[-1] = self.lines[-1][: self.cur_col]
                    elif code == "J" and param == "2":
                        self.clear()
                    elif code == "D":
                        step = int(param) if param.isdigit() else 1
                        self.cur_col = max(0, self.cur_col - step)
                    elif code == "C":
                        step = int(param) if param.isdigit() else 1
                        self.cur_col = min(len(self.lines[-1]), self.cur_col + step)
                    i = j + 1
                    continue
            if c == "\r":
                self.cur_col = 0
            elif c == "\n":
                self.lines.append("")
                self.cur_col = 0
                if len(self.lines) > self.max_lines:
                    self.lines = self.lines[-self.max_lines :]
                if self.scroll:
                    self.scroll += 1
                    if self.scroll > self.max_lines:
                        self.scroll = self.max_lines
            elif c == "\x08":
                self.cur_col = max(0, self.cur_col - 1)
            elif c >= " " or c == "\t":
                ch = "    " if c == "\t" else c
                ln = self.lines[-1]
                if self.cur_col >= len(ln):
                    self.lines[-1] = ln + ch
                    self.cur_col = len(self.lines[-1])
                else:
                    self.lines[-1] = ln[: self.cur_col] + ch + ln[self.cur_col + len(ch) :]
                    self.cur_col += len(ch)
            i += 1


# Window borders: Unicode box-drawing characters when the terminal is
# UTF-8. curses' box() uses the terminal's line-drawing charset (ESC ( 0,
# then "lqqqk", "x", "mqqqj"), which shows as those letters when the
# terminal ignores the switch, e.g. after raw board bytes put it in
# another charset.
UTF8_BOX = "utf" in locale.nl_langinfo(locale.CODESET).lower()  # the C locale curses uses


def draw_box(win, attr: int) -> None:
    h, w = win.getmaxyx()
    if not UTF8_BOX:
        win.attron(attr)
        win.box()
        win.attroff(attr)
        return
    rows = [(0, "\u250c" + "\u2500" * (w - 2) + "\u2510")]
    rows += [(y, "\u2502") for y in range(1, h - 1)]
    rows += [(h - 1, "\u2514" + "\u2500" * (w - 2) + "\u2518")]
    for y, t in rows:
        try:
            win.addstr(y, 0, t, attr)
            if len(t) == 1:
                win.addstr(y, w - 1, t, attr)
        except curses.error:
            pass  # the bottom-right cell: written, but the cursor can't advance


def draw_pane(
    win, buf: PaneBuf, color_attr: int, focused: bool = False,
    sel: tuple[int, int, int, int] | None = None, tag_extra: str = "",
) -> list[tuple[str, bool]]:
    """Draw one window. Returns its visible rows, (text, continues the row
    above) for a wrapped line, so a selection can be copied. `sel`: the
    selected text, (row0, col0, row1, col1) in inner coordinates, start
    before end, shown in reverse video."""
    win.erase()
    h, w = win.getmaxyx()
    if h < 3 or w < 6:
        return []
    border_attr = color_attr | (curses.A_BOLD if focused else 0)
    draw_box(win, border_attr)

    inner_h = h - 2
    inner_w = w - 2
    vis: list[tuple[str, bool]] = []
    for raw_ln in buf.lines:
        clean = CSI_RE.sub("", raw_ln)
        if not clean:
            vis.append(("", False))
        else:
            for k in range(0, len(clean), inner_w):
                vis.append((clean[k : k + inner_w], k > 0))
    buf.max_scroll = max(0, len(vis) - inner_h)
    if buf.scroll > buf.max_scroll:
        buf.scroll = buf.max_scroll
    if buf.scroll > 0:
        end = max(inner_h, len(vis) - buf.scroll)
        tail = vis[max(0, end - inner_h) : end]
    else:
        tail = vis[-inner_h:]

    win.attron(border_attr)
    scroll_tag = f" [SCROLL {buf.scroll}/{buf.max_scroll}]" if buf.scroll > 0 else ""
    tag = (" [FOCUS]" if focused else "") + scroll_tag + tag_extra
    hdr = f" {buf.title}{tag} "
    if len(hdr) > w - 4:
        hdr = hdr[: w - 5] + " "
    if len(hdr) < w - 2:
        hdr_attr = (border_attr | curses.A_REVERSE) if focused else (color_attr | curses.A_BOLD)
        win.addstr(0, 2, hdr, hdr_attr)
    win.attroff(border_attr)
    for row, (ln, _) in enumerate(tail):
        try:
            win.addnstr(1 + row, 1, ln, inner_w)
        except curses.error:
            pass
    if sel is not None:
        r0, c0, r1, c1 = sel
        for row in range(max(r0, 0), min(r1, len(tail) - 1) + 1):
            a = c0 if row == r0 else 0
            b = c1 if row == r1 else inner_w - 1
            seg = tail[row][0].ljust(inner_w)[a : b + 1]
            try:
                win.addnstr(1 + row, 1 + a, seg, inner_w - a, curses.A_REVERSE)
            except curses.error:
                pass
    if focused and tail and sel is None:
        cy = 1 + len(tail) - 1
        cx = 1 + (min(buf.cur_col, inner_w - 1) if buf.scroll == 0 else 0)
        try:
            win.move(cy, cx)
        except curses.error:
            pass
    win.noutrefresh()
    return tail


def sel_text(rows: list[tuple[str, bool]], sel: tuple[int, int, int, int]) -> str:
    """The text of a selection over draw_pane()'s rows: a wrapped line is
    joined back without a newline; trailing blanks are dropped."""
    r0, c0, r1, c1 = sel
    out = ""
    for row in range(r0, min(r1, len(rows) - 1) + 1):
        text, _ = rows[row]
        a = c0 if row == r0 else 0
        b = c1 + 1 if row == r1 else len(text)
        piece = text[a:b]
        nxt_cont = row + 1 < len(rows) and rows[row + 1][1]
        if row < r1 and not nxt_cont:
            piece = piece.rstrip() + "\n"
        out += piece
    return out.rstrip(" ")


def copy_to_clipboard(text: str) -> None:
    """Put text on the system clipboard: OSC 52 (the terminal does it:
    kitty, foot, alacritty, wezterm, xterm with allowWindowOps, tmux with
    set-clipboard) and, when there is one, wl-copy / xclip / xsel."""
    b64 = base64.b64encode(text.encode("utf-8")).decode("ascii")
    try:
        os.write(sys.stdout.fileno(), f"\x1b]52;c;{b64}\x07".encode("ascii"))
    except OSError:
        pass
    tools = []
    if os.environ.get("WAYLAND_DISPLAY"):
        tools.append(["wl-copy"])
    if os.environ.get("DISPLAY"):
        tools += [["xclip", "-selection", "clipboard"], ["xsel", "-b", "-i"]]
    for cmd in tools:
        if shutil.which(cmd[0]):
            try:
                pr = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                                      stderr=subprocess.DEVNULL, start_new_session=True)
                pr.stdin.write(text.encode("utf-8"))
                pr.stdin.close()
            except OSError:
                continue
            break


def paste_bytes(text: str) -> bytes:
    """Pasted text as typed keys: line ends become RETURN (\\r)."""
    t = text.replace("\r\n", "\r").replace("\n", "\r")
    return t.encode("utf-8", errors="replace")


MOUSE_SGR_RE = re.compile(rb"\x1b\[<(\d+);(\d+);(\d+)([Mm])")
PAGE_KEY_RE = re.compile(rb"\x1b\[([56])(?:;\d+)?~")
# The terminal modes the TUI uses: mouse clicks (1000) and drags (1002),
# SGR coordinates (1006), bracketed paste (2004).
# First, a clean charset: G0 and G1 ASCII, G0 in use (SI), whatever raw
# board output left before.
MODES_ON = b"\x1b(B\x1b)B\x0f\x1b[?1000h\x1b[?1002h\x1b[?1006h\x1b[?2004h"
MODES_OFF = b"\x1b[?2004l\x1b[?1006l\x1b[?1002l\x1b[?1000l"
PASTE_BEGIN = b"\x1b[200~"
PASTE_END = b"\x1b[201~"
# Pasted text is typed in pieces: the board's input rings are 64 bytes.
PASTE_CHUNK = 16
PASTE_GAP_S = 0.02
PASTE_LINE_TIMEOUT_S = 5.0  # longest wait for the prompt after a pasted line


def run_tui(dev: str) -> int:
    fd = open_serial(dev)
    parser = MuxParser()

    if not enter_mux_mode(fd, parser):
        os.close(fd)
        sys.stderr.write("ERROR: board did not respond with its shell prompt / mux: ON\n")
        return 1

    root_pane = PaneBuf("Root Shell (tty0) | Ctrl-W/click focus | PgUp/PgDn/wheel scroll | drag: copy | paste | Ctrl-K clear | Ctrl-] quit")
    root_pane.feed("RP2350-UnixLite Interactive Multi-Window Shell + Dynamic App PTYs\n")
    root_pane.feed("Try: exec case-arm.elf  (then Ctrl-W or click its window & type!)\n")
    root_pane.feed("     spawn prod-arm.elf cons-arm.elf  |  exec quiet-arm.elf  |  kill all\n")
    root_pane.feed(SHELL_PROMPT)

    # Dynamic map of active/recent app PTY panes: ch -> PaneBuf (created on \x1eO!)
    app_panes: dict[int, PaneBuf] = {}

    def curses_main(stdscr) -> None:
        curses.start_color()
        curses.use_default_colors()
        curses.init_pair(1, curses.COLOR_CYAN, -1)
        curses.init_pair(2, curses.COLOR_GREEN, -1)
        curses.init_pair(3, curses.COLOR_YELLOW, -1)
        curses.init_pair(4, curses.COLOR_MAGENTA, -1)
        curses.init_pair(5, curses.COLOR_BLUE, -1)
        curses.raw()
        stdscr.nodelay(True)
        stdscr.keypad(False)

        # SGR mouse reporting (clicks focus a window; with button-motion
        # events, a drag selects text) and bracketed paste (pasted text
        # arrives between ESC[200~ and ESC[201~, so it is never taken for
        # Ctrl-W, Ctrl-K or a mouse event).
        os.write(sys.stdout.fileno(), MODES_ON)

        tfd = sys.stdin.fileno()
        tail0 = ""
        focused_ch = 0
        # Bounding boxes of rendered windows for mouse-click focus: (ch, y0, y1, x0, x1)
        pane_rects: list[tuple[int, int, int, int, int]] = []
        dirty = True
        # Copy: the rows each window shows, (ch -> (inner top, inner left,
        # inner height, inner width, rows)); the drag's anchor and the
        # selection, (ch, row0, col0, row1, col1); the last text copied.
        pane_view: dict[int, tuple[int, int, int, int, list]] = {}
        anchor: tuple[int, int, int] | None = None
        sel: tuple[int, int, int, int, int] | None = None
        clip = ""
        note, note_until = "", 0.0
        # Paste: bytes waiting to be typed into a window, (ch, bytes), sent
        # paced (PASTE_CHUNK every PASTE_GAP_S); in the root shell a line
        # waits for the prompt before the next is sent.
        paste_q: list[list] = []
        paste_wait_prompt = False
        paste_deadline = 0.0
        paste_next = 0.0
        in_paste = False
        paste_buf = bytearray()

        def queue_paste(ch: int, data: bytes) -> None:
            if data:
                paste_q.append([ch, bytearray(data)])

        def pane_at(mx: int, my: int) -> int | None:
            for pch, y0, y1, x0, x1 in pane_rects:
                if y0 <= my < y1 and x0 <= mx < x1:
                    return pch
            return None

        def cell_in(ch: int, mx: int, my: int) -> tuple[int, int]:
            top, left, ih, iw, _ = pane_view[ch]
            return (min(max(my - top, 0), ih - 1), min(max(mx - left, 0), iw - 1))

        def sel_of(ch: int) -> tuple[int, int, int, int] | None:
            if sel is None or sel[0] != ch:
                return None
            _, ra, ca, rb, cb = sel
            if (ra, ca) > (rb, cb):
                ra, ca, rb, cb = rb, cb, ra, ca
            return (ra, ca, rb, cb)

        def cycle_focus() -> None:
            nonlocal focused_ch
            order = [0] + sorted(app_panes.keys())
            if focused_ch not in order:
                focused_ch = 0
            else:
                focused_ch = order[(order.index(focused_ch) + 1) % len(order)]

        def scroll_pane(ch: int, delta: int) -> None:
            nonlocal dirty
            pb = root_pane if ch == 0 else app_panes.get(ch)
            if pb is None:
                return
            new_scroll = max(0, min(pb.max_scroll, pb.scroll + delta))
            if new_scroll != pb.scroll:
                pb.scroll = new_scroll
                dirty = True

        def render_all() -> None:
            nonlocal focused_ch
            H, W = stdscr.getmaxyx()
            if H < 4 or W < 20:
                return
            chs = sorted(app_panes.keys())
            if focused_ch != 0 and focused_ch not in app_panes:
                focused_ch = 0
            pane_rects.clear()
            focused_win = None

            pane_view.clear()
            tag0 = f" [{note}]" if note and time.monotonic() < note_until else ""

            def draw(ch, win, buf, col, foc, y0, x0):
                rows = draw_pane(win, buf, col, focused=foc, sel=sel_of(ch),
                                 tag_extra=tag0 if foc else "")
                h_, w_ = win.getmaxyx()
                pane_view[ch] = (y0 + 1, x0 + 1, max(h_ - 2, 1), max(w_ - 2, 1), rows)

            if not chs:
                w0 = curses.newwin(H, W, 0, 0)
                pane_rects.append((0, 0, H, 0, W))
                draw(0, w0, root_pane, curses.color_pair(1), focused_ch == 0, 0, 0)
                focused_win = w0
            else:
                left_w = max(24, (W * 52) // 100)
                right_w = max(12, W - left_w)
                n = len(chs)
                base_h = max(3, H // n)
                y = 0
                w0 = curses.newwin(H, left_w, 0, 0)
                pane_rects.append((0, 0, H, 0, left_w))
                # Draw non-focused panes first, focused pane last so cursor lands inside it!
                right_wins: list[tuple[int, object, int, int]] = []
                for idx, ch in enumerate(chs):
                    ph = (H - y) if (idx == n - 1) else min(base_h, H - y)
                    if ph < 3:
                        break
                    wp = curses.newwin(ph, right_w, y, left_w)
                    pane_rects.append((ch, y, y + ph, left_w, left_w + right_w))
                    right_wins.append((ch, wp, curses.color_pair(2 + (idx % 4)), y))
                    y += ph
                if focused_ch != 0:
                    draw(0, w0, root_pane, curses.color_pair(1), False, 0, 0)
                for ch, wp, col, py in right_wins:
                    if ch != focused_ch:
                        draw(ch, wp, app_panes[ch], col, False, py, left_w)
                if focused_ch == 0:
                    draw(0, w0, root_pane, curses.color_pair(1), True, 0, 0)
                    focused_win = w0
                else:
                    for ch, wp, col, py in right_wins:
                        if ch == focused_ch:
                            draw(ch, wp, app_panes[ch], col, True, py, left_w)
                            focused_win = wp
                            break
            if focused_win is not None:
                focused_win.noutrefresh()
            curses.doupdate()

        try:
            while True:
                if dirty:
                    render_all()
                    dirty = False

                now = time.monotonic()
                if note and now >= note_until:
                    note = ""
                    dirty = True
                # Type the next piece of pasted text.
                if paste_q and now >= paste_next:
                    if paste_wait_prompt and now < paste_deadline:
                        pass  # the root shell is still running the last line
                    else:
                        paste_wait_prompt = False
                        pch, pdata = paste_q[0]
                        if pch != 0 and pch not in app_panes:
                            paste_q.pop(0)  # its window has gone
                        else:
                            n_send = min(PASTE_CHUNK, len(pdata))
                            if pch == 0 and b"\r" in pdata[:n_send]:
                                n_send = pdata.index(b"\r") + 1
                            piece = bytes(pdata[:n_send])
                            del pdata[:n_send]
                            send_window_input(fd, pch, piece)
                            if pch == 0 and piece.endswith(b"\r") and (pdata or len(paste_q) > 1):
                                paste_wait_prompt = True
                                paste_deadline = now + PASTE_LINE_TIMEOUT_S
                                tail0 = ""
                            if not pdata:
                                paste_q.pop(0)
                            paste_next = now + PASTE_GAP_S
                r, _, _ = select.select([fd, tfd], [], [], 0.01 if paste_q else 0.1)
                if fd in r:
                    try:
                        raw = os.read(fd, 4096)
                    except BlockingIOError:
                        raw = b""
                    if raw:
                        for kind, ch, payload in parser.feed(raw):
                            if kind == "open" and ch > 0:
                                info = str(payload)
                                if ":" in info:
                                    pid_s, name_s = info.split(":", 1)
                                    title = f"tty{ch}: {name_s} (pid={pid_s}) [RUN]"
                                else:
                                    title = f"tty{ch}: {info} [RUN]"
                                app_panes[ch] = PaneBuf(title)
                                dirty = True
                            elif kind == "close" and ch > 0:
                                info_s = str(payload)
                                if info_s.startswith("K:"):
                                    if ch in app_panes:
                                        del app_panes[ch]
                                        if focused_ch == ch:
                                            focused_ch = 0
                                        dirty = True
                                else:
                                    pb = app_panes.get(ch)
                                    if pb is not None:
                                        pb.alive = False
                                        pb.title = pb.title.replace("[RUN]", f"[EXIT {info_s}]")
                                        dirty = True
                            elif kind == "data":
                                txt = bytes(payload).decode("utf-8", errors="replace")
                                if ch == 0:
                                    root_pane.feed(txt)
                                    tail0 = (tail0 + txt)[-64:]
                                    if paste_wait_prompt and tail0.endswith(PROMPT):
                                        paste_wait_prompt = False
                                else:
                                    if ch not in app_panes:
                                        app_panes[ch] = PaneBuf(f"tty{ch} [RUN]")
                                    app_panes[ch].feed(txt)
                                dirty = True
                        if "bye! (shell exiting)" in tail0:
                            break
                if tfd in r:
                    try:
                        chb = os.read(tfd, 256)
                    except BlockingIOError:
                        chb = b""
                    if not chb:
                        break
                    # Bracketed paste: the text between ESC[200~ and ESC[201~
                    # (it may span reads) is typed into the focused window.
                    plain = bytearray()
                    rest = chb
                    while rest:
                        if in_paste:
                            k = rest.find(PASTE_END)
                            if k < 0:
                                paste_buf += rest
                                rest = b""
                            else:
                                paste_buf += rest[:k]
                                rest = rest[k + len(PASTE_END):]
                                in_paste = False
                                queue_paste(focused_ch, paste_bytes(paste_buf.decode("utf-8", errors="replace")))
                                paste_buf = bytearray()
                        else:
                            k = rest.find(PASTE_BEGIN)
                            if k < 0:
                                plain += rest
                                rest = b""
                            else:
                                plain += rest[:k]
                                rest = rest[k + len(PASTE_BEGIN):]
                                in_paste = True
                    chb = bytes(plain)
                    if b"\x1d" in chb:  # Ctrl-] quits cleanly
                        break

                    # The mouse: a left click focuses a window, a left drag
                    # selects text and copies it on release, a middle or
                    # right click pastes the last copy into that window.
                    def _on_mouse(m: re.Match) -> bytes:
                        nonlocal focused_ch, dirty, anchor, sel, clip, note, note_until
                        btn = int(m.group(1))
                        mx = int(m.group(2)) - 1
                        my = int(m.group(3)) - 1
                        press = m.group(4) == b"M"
                        pch = pane_at(mx, my)
                        if (btn & 64) and press:  # wheel up/down over a pane
                            target = pch if pch is not None else focused_ch
                            scroll_pane(target, 3 if (btn & 3) == 0 else -3)
                            return b""
                        if btn == 0 and press:  # left press
                            if pch is not None:
                                if focused_ch != pch:
                                    focused_ch = pch
                                if pch in pane_view:
                                    r_, c_ = cell_in(pch, mx, my)
                                    anchor = (pch, r_, c_)
                            sel = None
                            dirty = True
                        elif btn == 32 and press and anchor is not None:  # drag
                            ach, ar, ac = anchor
                            if ach in pane_view:
                                r_, c_ = cell_in(ach, mx, my)
                                sel = (ach, ar, ac, r_, c_)
                                dirty = True
                        elif btn == 0 and not press:  # left release
                            if sel is not None and (sel[1], sel[2]) != (sel[3], sel[4]):
                                s4 = sel_of(sel[0])
                                rows = pane_view.get(sel[0], (0, 0, 0, 0, []))[4]
                                text = sel_text(rows, s4) if s4 else ""
                                if text:
                                    clip = text
                                    copy_to_clipboard(text)
                                    note, note_until = f"copied {len(text)} chars", time.monotonic() + 2.0
                                    dirty = True
                            anchor = None
                        elif btn in (1, 2) and press:  # middle / right press
                            if pch is not None:
                                focused_ch = pch
                                dirty = True
                                if clip:
                                    queue_paste(pch, paste_bytes(clip))
                        return b""

                    chb = MOUSE_SGR_RE.sub(_on_mouse, chb)

                    def _on_page(m: re.Match) -> bytes:
                        up = m.group(1) == b"5"
                        pv = pane_view.get(focused_ch)
                        page = max(1, (pv[2] - 1) if pv else 10)
                        scroll_pane(focused_ch, page if up else -page)
                        return b""

                    chb = PAGE_KEY_RE.sub(_on_page, chb)
                    if chb and sel is not None:  # typing clears the selection
                        sel = None
                        dirty = True
                    # Ctrl-W (0x17) or F2 (\x1bOQ / \x1b[12~) cycles window focus!
                    for seq in (b"\x17", b"\x1bOQ", b"\x1b[12~"):
                        while seq in chb:
                            cycle_focus()
                            dirty = True
                            chb = chb.replace(seq, b"", 1)
                    if b"\x0b" in chb:  # Ctrl-K closes exited app panes
                        for ch in [c for c, pb in app_panes.items() if not pb.alive]:
                            del app_panes[ch]
                            if focused_ch == ch:
                                focused_ch = 0
                        dirty = True
                        chb = chb.replace(b"\x0b", b"")
                    if chb:
                        send_window_input(fd, focused_ch, chb)
        finally:
            os.write(sys.stdout.fileno(), MODES_OFF)

    try:
        curses.wrapper(curses_main)
        return 0
    finally:
        leave_mux_mode(fd)
        os.close(fd)
        print("==> Disconnected from dynamic mux (mux off restored).")


def main() -> int:
    args = sys.argv[1:]
    mode = "tui"
    dev = "/dev/ttyACM0"
    pre_slots = 0
    i = 0
    while i < len(args):
        a = args[i]
        if a == "--pty":
            mode = "pty"
        elif a == "--test":
            mode = "test"
        elif a == "--slots" and i + 1 < len(args):
            pre_slots = max(0, min(8, int(args[i + 1])))
            i += 1
        elif a in ("-h", "--help"):
            print(__doc__)
            return 0
        else:
            dev = a
        i += 1

    if mode == "test":
        return run_test(dev)
    if mode == "pty":
        return run_pty(dev, pre_slots=pre_slots)
    return run_tui(dev)


if __name__ == "__main__":
    sys.exit(main())
