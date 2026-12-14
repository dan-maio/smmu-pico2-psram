#!/usr/bin/env python3
"""
mux.py - Per-App Virtual Terminal Multiplexer for RP2350-UnixLite over UART0.

Decodes RP2350-UnixLite's atomic ASCII-safe frames (`\\x1e<ch><payload>\\x1f`):
  ch 0 -> Kernel / Shell (`rp2350:/# `)
  ch 1 -> Process Slot 0 (`proc0` - all threads of App 0 across Core 0 & Core 1)
  ch 2 -> Process Slot 1 (`proc1` - all threads of App 1 across Core 0 & Core 1)

Modes:
  ./mux.py [/dev/ttyACM0]          # Live 3-pane curses split-screen TUI
  ./mux.py --pty [/dev/ttyACM0]    # Expose 3 real Linux PTYs (/tmp/rp2350-*)
  ./mux.py --test [/dev/ttyACM0]   # Automated multi-channel + SMP hardware test
"""

import curses
import fcntl
import os
import pty
import re
import select
import signal
import sys
import termios
import time

RS = 0x1E
US = 0x1F
PROMPT = "rp2350:/# "
CSI_RE = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")


class MuxParser:
    """Streaming decoder for \\x1e<ch><payload>\\x1f frames (stray bytes -> ch 0)."""

    def __init__(self) -> None:
        self.state = 0  # 0=outside, 1=expect ch, 2=in payload
        self.ch = 0
        self.buf = bytearray()

    def feed(self, data: bytes) -> list[tuple[int, bytes]]:
        out: list[tuple[int, bytes]] = []
        plain = bytearray()

        def flush_plain() -> None:
            if plain:
                out.append((0, bytes(plain)))
                plain.clear()

        for b in data:
            if self.state == 0:
                if b == RS:
                    flush_plain()
                    self.state = 1
                else:
                    plain.append(b)
            elif self.state == 1:
                if b in (ord("0"), ord("1"), ord("2")):
                    self.ch = b - ord("0")
                    self.buf.clear()
                    self.state = 2
                elif b == RS:
                    self.state = 1
                else:
                    self.state = 0
            else:  # state == 2
                if b == US:
                    if self.buf:
                        out.append((self.ch, bytes(self.buf)))
                        self.buf.clear()
                    self.state = 0
                elif b == RS:
                    # Resync if a frame was truncated
                    if self.buf:
                        out.append((self.ch, bytes(self.buf)))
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
    attrs = termios.tcgetattr(fd)
    attrs[0] = 0
    attrs[1] = 0
    attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
    attrs[3] = 0
    attrs[4] = termios.B115200
    attrs[5] = termios.B115200
    attrs[6][termios.VMIN] = 0
    attrs[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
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


def read_mux_until(
    fd: int,
    parser: MuxParser,
    needle: str,
    timeout: float = 10.0,
    end_only: bool = False,
) -> dict[int, str]:
    ch_text = {0: "", 1: "", 2: ""}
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
        for ch, payload in parser.feed(raw):
            txt = payload.decode("utf-8", errors="replace").replace("\r", "")
            ch_text[ch] = ch_text.get(ch, "") + txt
        t0 = ch_text[0]
        if end_only:
            if t0.endswith(needle) and "\n" in t0:
                return ch_text
        elif needle in t0:
            return ch_text
    return ch_text


def enter_mux_mode(fd: int, parser: MuxParser) -> bool:
    drain_serial(fd)
    # Ensure clean prompt even if board was previously in mux or exited state
    os.write(fd, b"\r")
    res = read_mux_until(fd, parser, PROMPT, timeout=3.0, end_only=True)
    if not res[0].endswith(PROMPT):
        os.write(fd, b"\r")
        res = read_mux_until(fd, parser, PROMPT, timeout=3.0, end_only=True)
    if not res[0].endswith(PROMPT):
        return False
    write_slow(fd, "mux on\r")
    res = read_mux_until(fd, parser, PROMPT, timeout=4.0, end_only=True)
    return "mux: ON" in res[0]


def leave_mux_mode(fd: int) -> None:
    try:
        os.write(fd, b"\x03")  # cancel any partial line
        time.sleep(0.03)
        write_slow(fd, "mux off\r")
        time.sleep(0.15)
        drain_serial(fd, quiet_s=0.1, max_s=0.3)
    except OSError:
        pass


# ---------------------------------------------------------------------------
# Mode 1: Automated Hardware Verification (`--test`)
# ---------------------------------------------------------------------------


def run_test(dev: str) -> int:
    print(f"=== RP2350-UnixLite SMP + Per-App Mux Hardware Test ({dev}) ===")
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
        chk(ok, "enter mux mode (`mux on`) on ch 0")
        if not ok:
            return 1

        # Test 1: Single multi-threaded PIC app using BOTH Core 0 + Core 1!
        write_slow(fd, "exec SMPAPP.BIN\r")
        r1 = read_mux_until(fd, parser, PROMPT, timeout=12.0, end_only=True)
        chk("exited with 0x4" in r1[0], "exec SMPAPP.BIN exited cleanly on ch 0", repr(r1[0]))
        chk(
            "cpus=0+1" in r1[0],
            "SMPAPP.BIN ran across BOTH cores (`cpus=0+1`)",
            repr(r1[0]),
        )
        chk(
            "[SMPAPP t0]" in r1[1]
            and "[SMPAPP t1]" in r1[1]
            and "[SMPAPP] t0+t1 8MB OK" in r1[1],
            "ch 1 (proc0) captured BOTH t0 & t1 output + 8MB verification",
            repr(r1[1]),
        )
        chk(
            "cpu=0" in r1[1] and "cpu=1" in r1[1],
            "ch 1 (proc0) confirms live execution on both cpu=0 and cpu=1",
            repr(r1[1]),
        )
        chk(
            "[SMPAPP t0]" not in r1[0] and "[SMPAPP t1]" not in r1[0],
            "ch 0 (shell) has ZERO leaked app stdout from SMPAPP.BIN",
            repr(r1[0]),
        )
        chk(r1[2] == "", "ch 2 (proc1) stayed idle (0 bytes) during single exec", repr(r1[2]))

        print("       --- ch1 (proc0) captured ---")
        for ln in r1[1].strip().splitlines():
            print(f"         {ln}")

        # Test 2: Two simultaneous apps -> cleanly separated onto ch 1 and ch 2!
        write_slow(fd, "spawn HELLO.BIN VMEM.BIN\r")
        r2 = read_mux_until(fd, parser, PROMPT, timeout=15.0, end_only=True)
        chk(
            "dual-core spawn finished" in r2[0],
            "spawn HELLO.BIN VMEM.BIN finished cleanly on ch 0",
            repr(r2[0]),
        )
        chk(
            "HELLO PID=" in r2[1] and "OK" in r2[1] and "VMEM" not in r2[1],
            "ch 1 (proc0) received ONLY HELLO.BIN output",
            repr(r2[1]),
        )
        chk(
            "VMEM PID=" in r2[2] and "16MB OK" in r2[2] and "HELLO" not in r2[2],
            "ch 2 (proc1) received ONLY VMEM.BIN output",
            repr(r2[2]),
        )
        chk(
            "HELLO PID=" not in r2[0] and "VMEM PID=" not in r2[0],
            "ch 0 (shell) stayed 100% separate from both apps",
            repr(r2[0]),
        )

        # Test 3: 3 simultaneous unpinned threads (2-thread SMPAPP + 1-thread VMEM) on 2 cores!
        write_slow(fd, "spawn SMPAPP.BIN VMEM.BIN\r")
        r3 = read_mux_until(fd, parser, PROMPT, timeout=15.0, end_only=True)
        chk(
            "dual-core spawn finished" in r3[0]
            and "exit 0x4" in r3[0]
            and "exit 0x2" in r3[0],
            "spawn SMPAPP.BIN VMEM.BIN (3 unpinned threads on 2 cores) both exited OK",
            repr(r3[0]),
        )
        chk(
            "[SMPAPP] t0+t1 8MB OK" in r3[1] and "VMEM" not in r3[1],
            "ch 1 (proc0) cleanly captured 2-thread SMPAPP.BIN without VMEM mixing",
            repr(r3[1]),
        )
        chk(
            "VMEM PID=" in r3[2] and "16MB OK" in r3[2] and "SMPAPP" not in r3[2],
            "ch 2 (proc1) cleanly captured VMEM.BIN without SMPAPP mixing",
            repr(r3[2]),
        )

        # Verify 0 leaked frames after all multi-threaded SMP runs!
        write_slow(fd, "free\r")
        r4 = read_mux_until(fd, parser, PROMPT, timeout=6.0, end_only=True)
        chk(
            "32/32 frames" in r4[0] and "0 err" in r4[0],
            "free confirms 32/32 SRAM frames free & 0 SD errors",
            repr(r4[0]),
        )

        print(f"\n=== Mux + SMP Test Summary: {passed} pass / {failed} fail ===")
        print("RESULT:", "PASS" if failed == 0 else "FAIL")
        return 0 if failed == 0 else 1
    finally:
        leave_mux_mode(fd)
        os.close(fd)


# ---------------------------------------------------------------------------
# Mode 2: Real Linux Pseudo-Terminals (`--pty`)
# ---------------------------------------------------------------------------


def run_pty(dev: str) -> int:
    links = [
        (0, "/tmp/rp2350-shell"),
        (1, "/tmp/rp2350-proc0"),
        (2, "/tmp/rp2350-proc1"),
    ]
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

    try:
        if not enter_mux_mode(fd, parser):
            sys.stderr.write("ERROR: failed to enter mux mode on board\n")
            return 1

        for ch, link in links:
            mfd, sfd = pty.openpty()
            # Keep slave raw so VT100 sequences pass through cleanly
            attrs = termios.tcgetattr(sfd)
            attrs[0] = 0
            attrs[1] = 0
            attrs[3] = 0
            termios.tcsetattr(sfd, termios.TCSANOW, attrs)
            fl = fcntl.fcntl(mfd, fcntl.F_GETFL)
            fcntl.fcntl(mfd, fcntl.F_SETFL, fl | os.O_NONBLOCK)
            sname = os.ttyname(sfd)
            try:
                os.unlink(link)
            except FileNotFoundError:
                pass
            os.symlink(sname, link)
            masters[ch] = mfd
            slaves[ch] = sfd
            created_links.append(link)

        print("==> RP2350-UnixLite Linux PTY Bridge active! Open separate terminals:")
        print("      Terminal 1 (Shell):  screen /tmp/rp2350-shell   (or: picocom /tmp/rp2350-shell)")
        print("      Terminal 2 (App 0):  cat /tmp/rp2350-proc0")
        print("      Terminal 3 (App 1):  cat /tmp/rp2350-proc1")
        print("==> Press Ctrl-C here to cleanly disable mux mode and exit.\n")
        sys.stdout.flush()

        # Send initial prompt to /tmp/rp2350-shell
        os.write(masters[0], PROMPT.encode("ascii"))

        while not stop:
            watch = [fd, masters[0]]
            r, _, _ = select.select(watch, [], [], 0.15)
            if fd in r:
                try:
                    raw = os.read(fd, 4096)
                except BlockingIOError:
                    raw = b""
                if raw:
                    for ch, payload in parser.feed(raw):
                        m = masters.get(ch)
                        if m is not None:
                            try:
                                os.write(m, payload)
                            except OSError:
                                pass
            if masters[0] in r:
                try:
                    inp = os.read(masters[0], 256)
                except BlockingIOError:
                    inp = b""
                if inp:
                    os.write(fd, inp)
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
        print("\n==> PTY bridge stopped & mux mode disabled.")


# ---------------------------------------------------------------------------
# Mode 3: Built-in 3-Pane Split-Screen Curses TUI (Default)
# ---------------------------------------------------------------------------


class PaneBuf:
    """Line-oriented scrollback buffer with basic VT100 line-edit handling."""

    def __init__(self, max_lines: int = 500) -> None:
        self.lines: list[str] = [""]
        self.cur_col = 0
        self.max_lines = max_lines

    def clear(self) -> None:
        self.lines = [""]
        self.cur_col = 0

    def feed(self, text: str) -> None:
        i = 0
        n = len(text)
        while i < n:
            c = text[i]
            if c == "\x1b" and i + 1 < n and text[i + 1] == "[":
                # Parse simple CSI sequence
                j = i + 2
                while j < n and not ("@" <= text[j] <= "~"):
                    j += 1
                if j < n:
                    code = text[j]
                    param = text[i + 2 : j]
                    if code == "K":  # erase to end of line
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


def draw_pane(win, title: str, buf: PaneBuf, color_attr: int, show_cursor: bool = False) -> None:
    win.erase()
    h, w = win.getmaxyx()
    if h < 3 or w < 6:
        return
    win.attron(color_attr)
    win.box()
    hdr = f" {title} "
    if len(hdr) < w - 2:
        win.addstr(0, 2, hdr, color_attr | curses.A_BOLD)
    win.attroff(color_attr)

    inner_h = h - 2
    inner_w = w - 2
    # Soft-wrap lines to inner_w
    vis: list[str] = []
    for raw_ln in buf.lines:
        clean = CSI_RE.sub("", raw_ln)
        if not clean:
            vis.append("")
        else:
            for k in range(0, len(clean), inner_w):
                vis.append(clean[k : k + inner_w])
    tail = vis[-inner_h:]
    for row, ln in enumerate(tail):
        try:
            win.addnstr(1 + row, 1, ln, inner_w)
        except curses.error:
            pass
    if show_cursor and tail:
        cy = 1 + len(tail) - 1
        cx = 1 + min(buf.cur_col, inner_w - 1)
        try:
            win.move(cy, cx)
        except curses.error:
            pass
    win.noutrefresh()


def run_tui(dev: str) -> int:
    fd = open_serial(dev)
    parser = MuxParser()

    if not enter_mux_mode(fd, parser):
        os.close(fd)
        sys.stderr.write("ERROR: board did not respond with 'rp2350:/# ' / mux: ON\n")
        return 1

    panes = {0: PaneBuf(), 1: PaneBuf(), 2: PaneBuf()}
    panes[0].feed("RP2350-UnixLite 3-Pane Mux | Ctrl-] quit | Ctrl-K clear app panes\n")
    panes[0].feed("Try: exec SMPAPP.BIN   or   spawn SMPAPP.BIN VMEM.BIN\n")
    panes[0].feed(PROMPT)
    panes[1].feed("(waiting for proc0 output...)\n")
    panes[2].feed("(waiting for proc1 output...)\n")
    p1_touched = False
    p2_touched = False

    def curses_main(stdscr) -> None:
        nonlocal p1_touched, p2_touched
        curses.start_color()
        curses.use_default_colors()
        curses.init_pair(1, curses.COLOR_CYAN, -1)
        curses.init_pair(2, curses.COLOR_GREEN, -1)
        curses.init_pair(3, curses.COLOR_YELLOW, -1)
        curses.raw()
        stdscr.nodelay(True)
        stdscr.keypad(False)

        tfd = sys.stdin.fileno()
        tail0 = ""

        def make_wins():
            H, W = stdscr.getmaxyx()
            left_w = max(20, (W * 55) // 100)
            right_w = max(10, W - left_w)
            top_h = max(4, H // 2)
            bot_h = max(4, H - top_h)
            w0 = curses.newwin(H, left_w, 0, 0)
            w1 = curses.newwin(top_h, right_w, 0, left_w)
            w2 = curses.newwin(bot_h, right_w, top_h, left_w)
            return w0, w1, w2

        w0, w1, w2 = make_wins()
        dirty = True

        while True:
            if dirty:
                draw_pane(w1, "proc0 (ch 1 - App 0, Core 0+1)", panes[1], curses.color_pair(2))
                draw_pane(w2, "proc1 (ch 2 - App 1, Core 0+1)", panes[2], curses.color_pair(3))
                draw_pane(w0, "Shell (ch 0 - Ctrl-] quit)", panes[0], curses.color_pair(1), show_cursor=True)
                curses.doupdate()
                dirty = False

            r, _, _ = select.select([fd, tfd], [], [], 0.1)
            if fd in r:
                try:
                    raw = os.read(fd, 4096)
                except BlockingIOError:
                    raw = b""
                if raw:
                    for ch, payload in parser.feed(raw):
                        txt = payload.decode("utf-8", errors="replace")
                        if ch == 1 and not p1_touched:
                            panes[1].clear()
                            p1_touched = True
                        elif ch == 2 and not p2_touched:
                            panes[2].clear()
                            p2_touched = True
                        if ch in panes:
                            panes[ch].feed(txt)
                            if ch == 0:
                                tail0 = (tail0 + txt)[-64:]
                    dirty = True
                    if "bye! (shell exiting)" in tail0:
                        break
            if tfd in r:
                try:
                    chb = os.read(tfd, 64)
                except BlockingIOError:
                    chb = b""
                if not chb:
                    break
                if b"\x1d" in chb:  # Ctrl-]
                    break
                if b"\x0b" in chb:  # Ctrl-K clears proc0 & proc1 panes
                    panes[1].clear()
                    panes[2].clear()
                    dirty = True
                    chb = chb.replace(b"\x0b", b"")
                if chb:
                    os.write(fd, chb)

    try:
        curses.wrapper(curses_main)
        return 0
    finally:
        leave_mux_mode(fd)
        os.close(fd)
        print("==> Disconnected from 3-pane mux (mux off restored).")


def main() -> int:
    args = sys.argv[1:]
    mode = "tui"
    dev = "/dev/ttyACM0"
    for a in args:
        if a == "--pty":
            mode = "pty"
        elif a == "--test":
            mode = "test"
        elif a in ("-h", "--help"):
            print(__doc__)
            return 0
        else:
            dev = a

    if mode == "test":
        return run_test(dev)
    if mode == "pty":
        return run_pty(dev)
    return run_tui(dev)


if __name__ == "__main__":
    sys.exit(main())
