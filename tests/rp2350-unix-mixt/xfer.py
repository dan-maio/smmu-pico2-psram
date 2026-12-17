#!/usr/bin/env python3
"""
xfer.py - CRC32-verified host <-> RP2350-UnixLite FAT32 file transfer over UART0.

Usage:
  ./xfer.py push /dev/ttyACM0 <local_file> [REMOTE_83_NAME]
  ./xfer.py pull /dev/ttyACM0 <REMOTE_83_NAME> [local_file]
  ./xfer.py cmd  /dev/ttyACM0 "<shell command>"

Zero external dependencies (Python stdlib only: os, fcntl, select, termios, zlib).
"""

import fcntl
import json
import os
import pathlib
import select
import sys
import termios
import time
import zlib

# The shell prompt is "rp2350-arm:/# " on the ARM root and "rp2350-riscv:/# "
# on the RISC-V root: match on the end they share.
PROMPT = ":/# "


def open_serial(dev: str) -> int:
    fd = os.open(dev, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    fcntl.ioctl(fd, termios.TIOCEXCL)
    # Bounce baud 9600 -> 115200 to force CDC-ACM SET_LINE_CODING on XV-Link
    # so any stale 1 KB ring-buffer lag is cleared before talking to the shell.
    for baud in (termios.B9600, termios.B115200):
        a = termios.tcgetattr(fd)
        a[0] = 0
        a[1] = 0
        a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL | baud
        a[3] = 0
        a[4] = baud
        a[5] = baud
        a[6][termios.VMIN] = 0
        a[6][termios.VTIME] = 0
        termios.tcsetattr(fd, termios.TCSANOW, a)
        time.sleep(0.03)
    termios.tcflush(fd, termios.TCIOFLUSH)
    return fd


def read_line(fd: int, timeout: float = 5.0) -> str:
    buf = bytearray()
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        r, _, _ = select.select([fd], [], [], min(0.1, max(0.01, deadline - time.monotonic())))
        if r:
            try:
                ch = os.read(fd, 1)
            except BlockingIOError:
                continue
            if not ch:
                continue
            if ch == b"\r":
                continue
            if ch == b"\n":
                return buf.decode("utf-8", errors="replace")
            buf.extend(ch)
    return buf.decode("utf-8", errors="replace")


def read_until_prompt(fd: int, timeout: float = 8.0) -> str:
    buf = []
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        r, _, _ = select.select([fd], [], [], min(0.15, max(0.02, deadline - time.monotonic())))
        if r:
            try:
                chunk = os.read(fd, 4096)
            except BlockingIOError:
                continue
            if chunk:
                buf.append(chunk.decode("utf-8", errors="replace").replace("\r", ""))
                joined = "".join(buf)
                if joined.endswith(PROMPT) and "\n" in joined:
                    return joined
    return "".join(buf)


def wake_prompt(fd: int) -> None:
    # Drain any stale output, then press CR to ensure a live shell prompt
    t0 = time.monotonic()
    while time.monotonic() - t0 < 2.0:
        r, _, _ = select.select([fd], [], [], 0.15)
        if not r:
            break
        try:
            os.read(fd, 4096)
        except BlockingIOError:
            break
    os.write(fd, b"\r")
    got = read_until_prompt(fd, timeout=3.0)
    if not got.endswith(PROMPT):
        os.write(fd, b"\r")
        got += read_until_prompt(fd, timeout=3.0)
    if not got.endswith(PROMPT):
        raise RuntimeError(f"Did not get '{PROMPT}' prompt on UART0 (got {got!r})")


def write_paced(fd: int, text: str) -> None:
    raw = text.encode("ascii")
    # Write in small bursts (12 B <= 16 B PL011 FIFO) for zero-drop reliability
    for i in range(0, len(raw), 12):
        os.write(fd, raw[i : i + 12])
        time.sleep(0.0012)


def rx_limit() -> int:
    """The largest file the board can receive: rx borrows the largest free
    block of its SRAM pool, at most the smaller root's pool
    (sram_pool_kb_arm / sram_pool_kb_riscv in the project's os_config.json;
    the board answers RX_ERR with its real limit); 40960 when the file is
    not found."""
    cfg = pathlib.Path(__file__).resolve().parents[2] / "os_config.json"
    try:
        sram = json.loads(cfg.read_text())["sram"]
        return min(int(sram["sram_pool_kb_arm"]["value"]), int(sram["sram_pool_kb_riscv"]["value"])) * 1024
    except (OSError, KeyError, ValueError, TypeError):
        return 40960


def do_push(fd: int, local_path: str, remote_name: str) -> int:
    data = pathlib.Path(local_path).read_bytes()
    size = len(data)
    full_crc = zlib.crc32(data) & 0xFFFFFFFF
    limit = rx_limit()
    if size == 0 or size > limit:  # the board's rx buffer: its SRAM pool
        print(f"ERROR: file size {size} out of range (1..{limit} B)")
        return 1

    wake_prompt(fd)
    t0 = time.monotonic()
    write_paced(fd, f"rx {remote_name} {size}\r")

    # Wait for RX_READY
    ready = False
    for _ in range(10):
        ln = read_line(fd, timeout=3.0)
        if ln.startswith("RX_READY"):
            ready = True
            break
        if ln.startswith("RX_ERR"):
            print(f"ERROR: board rejected upload: {ln}")
            return 1
    if not ready:
        print("ERROR: timeout waiting for RX_READY")
        return 1

    # Stream 64-byte chunks with per-chunk CRC32 & ACK/NAK retry
    chunk_sz = 64
    sent = 0
    while sent < size:
        chunk = data[sent : sent + chunk_sz]
        ccrc = zlib.crc32(chunk) & 0xFFFFFFFF
        frame = f"D {chunk.hex()} {ccrc:08x}\n"
        ok = False
        for attempt in range(4):
            write_paced(fd, frame)
            resp = read_line(fd, timeout=3.0).strip()
            if resp == "OK":
                ok = True
                break
        if not ok:
            write_paced(fd, "A\n")
            print(f"\nERROR: chunk failed at offset {sent}")
            return 1
        sent += len(chunk)

    # Final full-file CRC32 commit to FAT32 Partition 1
    write_paced(fd, f"E {full_crc:08x}\n")
    res = read_line(fd, timeout=5.0).strip()
    dt = time.monotonic() - t0
    _ = read_until_prompt(fd, timeout=2.0)

    if not res.startswith("RX_OK"):
        print(f"ERROR: commit failed: {res}")
        return 1
    print(f"[OK] Pushed '{local_path}' -> /{remote_name} ({size} B, CRC32=0x{full_crc:08x}) in {dt:.2f}s")
    return 0


def do_pull(fd: int, remote_name: str, local_path: str) -> int:
    wake_prompt(fd)
    t0 = time.monotonic()
    write_paced(fd, f"tx {remote_name}\r")

    size = -1
    exp_crc = 0
    for _ in range(10):
        ln = read_line(fd, timeout=3.0).strip()
        if ln.startswith("TX_BEGIN "):
            parts = ln.split()
            size = int(parts[1])
            exp_crc = int(parts[2], 16)
            break
        if ln.startswith("TX_ERR"):
            print(f"ERROR: {ln}")
            return 1
    if size < 0:
        print("ERROR: timeout waiting for TX_BEGIN")
        return 1

    out = bytearray()
    while True:
        ln = read_line(fd, timeout=4.0).strip()
        if ln == "TX_END":
            break
        if ln.startswith("D "):
            parts = ln.split()
            chunk = bytes.fromhex(parts[1])
            ccrc = int(parts[2], 16)
            if (zlib.crc32(chunk) & 0xFFFFFFFF) != ccrc:
                print(f"ERROR: chunk CRC mismatch at offset {len(out)}")
                return 1
            out.extend(chunk)
        elif ln.startswith("TX_ERR"):
            print(f"ERROR: {ln}")
            return 1

    _ = read_until_prompt(fd, timeout=2.0)
    calc_crc = zlib.crc32(out) & 0xFFFFFFFF
    if len(out) != size or calc_crc != exp_crc:
        print(f"ERROR: integrity mismatch len={len(out)}/{size} crc=0x{calc_crc:08x}/0x{exp_crc:08x}")
        return 1

    pathlib.Path(local_path).write_bytes(out)
    dt = time.monotonic() - t0
    print(f"[OK] Pulled /{remote_name} -> '{local_path}' ({size} B, CRC32=0x{calc_crc:08x}) in {dt:.2f}s")
    return 0


def do_cmd(fd: int, cmd: str) -> int:
    wake_prompt(fd)
    write_paced(fd, cmd + "\r")
    out = read_until_prompt(fd, timeout=10.0)
    body = out[: out.rfind("\n") + 1] if out.endswith(PROMPT) else out
    print(body.strip())
    return 0


def main() -> int:
    if len(sys.argv) < 4:
        print(__doc__.strip())
        return 1
    action, dev = sys.argv[1], sys.argv[2]
    fd = open_serial(dev)
    try:
        if action == "push":
            local = sys.argv[3]
            remote = sys.argv[4] if len(sys.argv) >= 5 else pathlib.Path(local).name
            return do_push(fd, local, remote)
        if action == "pull":
            remote = sys.argv[3]
            local = sys.argv[4] if len(sys.argv) >= 5 else remote
            return do_pull(fd, remote, local)
        if action == "cmd":
            return do_cmd(fd, " ".join(sys.argv[3:]))
        print(f"Unknown action: {action}")
        return 1
    finally:
        os.close(fd)


if __name__ == "__main__":
    sys.exit(main())
