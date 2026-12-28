#!/usr/bin/env python3
"""ptycmd.py [-t SEC] [-p PTY] CMD...: send each CMD to the board shell through
`mux.py --pty` (default /tmp/rp2350-root) and print the output up to the next
prompt (":/# ") or the timeout; answers the pager ("-- more: RETURN --").
Everything sent and received is appended to $PTYLOG (default
/tmp/claude-1000/board-shell.log), for `tail -f`. Never opens the serial port itself."""
import os, sys, time, termios, tty, select

args = sys.argv[1:]
tmo, path = 20.0, "/tmp/rp2350-root"
while args and args[0] in ("-t", "-p"):
    if args[0] == "-t": tmo = float(args[1])
    else: path = args[1]
    args = args[2:]

log = open(os.environ.get("PTYLOG", "/tmp/claude-1000/board-shell.log"), "a", buffering=1)
fd = os.open(path, os.O_RDWR | os.O_NOCTTY)


def read_until(t):
    out, end = b"", time.time() + t
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.2)
        if r:
            b = os.read(fd, 4096); out += b
            log.write(b.decode("utf-8", "replace").replace("\r", ""))
            if out.rstrip().endswith(b"RETURN --"):
                os.write(fd, b"\r"); end = time.time() + t
            elif out.rstrip().endswith(b":/#"):
                break
    return out

read_until(0.5)  # drop stale output
for cmd in args or [""]:
    for c in (cmd + "\r").encode():
        os.write(fd, bytes([c])); time.sleep(0.003)
    out = read_until(tmo).decode("utf-8", "replace").replace("\r", "")
    sys.stdout.write(out if out.strip() else f"[no reply in {tmo:.0f} s]\n")
    sys.stdout.write("\n"); sys.stdout.flush()
os.close(fd)
