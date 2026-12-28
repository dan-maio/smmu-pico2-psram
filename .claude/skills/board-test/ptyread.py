#!/usr/bin/env python3
"""ptyread.py [SEC] [N...]: print (and append to $PTYLOG) what the app PTYs
/tmp/rp2350-tty<N> of `mux.py --pty` hold, reading each for SEC seconds."""
import os, sys, time, tty, select, glob
sec = float(sys.argv[1]) if len(sys.argv) > 1 else 2.0
ns = sys.argv[2:] or sorted(p[len("/tmp/rp2350-tty"):] for p in glob.glob("/tmp/rp2350-tty*"))
log = open(os.environ.get("PTYLOG", "/tmp/claude-1000/board-shell.log"), "a", buffering=1)
for n in ns:
    try: fd = os.open(f"/tmp/rp2350-tty{n}", os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    except OSError as e: print(f"[tty{n}: {e.strerror}]"); continue
    out, end = b"", time.time() + sec
    while time.time() < end:
        if select.select([fd], [], [], 0.2)[0]:
            try: out += os.read(fd, 4096)
            except OSError: break
    os.close(fd)
    t = out.decode("utf-8", "replace").replace("\r", "")
    log.write(f"\n[tty{n}]\n{t}"); print(f"[tty{n}]\n{t}")
