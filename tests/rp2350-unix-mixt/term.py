#!/usr/bin/env python3
"""term.py - plain interactive terminal on the RP2350 UART (rp2350-arm:/# or rp2350-riscv:/# shell).

Usage: ./term.py [/dev/ttyACM0]     Ctrl-] or 'exit' quits.
Opens the port exclusively (TIOCEXCL): fails if another terminal has it.
"""
import fcntl, os, select, sys, termios, time, tty

dev = sys.argv[1] if len(sys.argv) > 1 else "/dev/ttyACM0"
try:
    sfd = os.open(dev, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    fcntl.ioctl(sfd, termios.TIOCEXCL)
except OSError as e:
    sys.stderr.write(f"ERROR: cannot exclusively open {dev}: {e} (another terminal open?)\n")
    sys.exit(1)
# Bounce baud 9600 -> 115200 to force CDC-ACM SET_LINE_CODING on the XV-Link
# probe, resetting its internal 1 KB UART-RX ring buffer (zero overflow lag).
for baud in (termios.B9600, termios.B115200):
    sattr = termios.tcgetattr(sfd)
    sattr[0] = 0
    sattr[1] = 0
    sattr[2] = termios.CS8 | termios.CREAD | termios.CLOCAL | baud
    sattr[3] = 0
    sattr[4] = baud
    sattr[5] = baud
    sattr[6][termios.VMIN] = 0
    sattr[6][termios.VTIME] = 0
    termios.tcsetattr(sfd, termios.TCSANOW, sattr)
    time.sleep(0.03)
termios.tcflush(sfd, termios.TCIOFLUSH)

tfd = sys.stdin.fileno()
is_tty = os.isatty(tfd)
old_tty = termios.tcgetattr(tfd) if is_tty else None
try:
    if is_tty:
        tty.setraw(tfd)
    os.write(sfd, b"\r")
    tail = b""
    while True:
        r, _, _ = select.select([tfd, sfd], [], [], 0.2)
        if sfd in r:
            try:
                data = os.read(sfd, 4096)
                if data:
                    os.write(sys.stdout.fileno(), data)
                    tail = (tail + data)[-64:]
                    if b"bye! (shell exiting)" in tail:
                        break
            except BlockingIOError:
                pass
        if tfd in r:
            ch = os.read(tfd, 64)
            if not ch:
                break
            if b"\x1d" in ch:
                break
            os.write(sfd, ch)
finally:
    if is_tty and old_tty is not None:
        termios.tcsetattr(tfd, termios.TCSADRAIN, old_tty)
    os.close(sfd)
    os.write(sys.stdout.fileno(), b"\r\n==> Disconnected.\r\n")
