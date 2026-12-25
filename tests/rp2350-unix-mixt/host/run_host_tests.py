#!/usr/bin/env python3
"""Run the host-Linux portability test suite for every dyn app and library.

Build first with `make -C tests/rp2350-unix-mixt/host` (or run `make test`).
Exit status is 0 only when all checks pass.
"""

import argparse
import pathlib
import shutil
import signal
import subprocess
import sys
import time


def clean_shm():
    shm = pathlib.Path("/dev/shm")
    if shm.is_dir():
        for p in shm.glob("unixmixt_*"):
            try:
                p.unlink()
            except OSError:
                pass


def run(bin_dir, run_dir, name, args=(), stdin_data=None, timeout=30.0,
        expect_rc=None, markers=(), forbid=()):
    exe = bin_dir / name
    p = subprocess.run(
        [str(exe), *args], cwd=run_dir, input=stdin_data, text=True,
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout,
    )
    out = p.stdout
    ok = True
    if expect_rc is not None and p.returncode != expect_rc:
        ok = False
    for m in markers:
        if m not in out:
            ok = False
    for m in forbid:
        if m in out:
            ok = False
    status = "PASS" if ok else "FAIL"
    detail = f"rc={p.returncode}"
    if not ok:
        detail += " expected_rc=" + str(expect_rc)
        if markers:
            detail += " markers=" + repr(markers)
        if forbid:
            detail += " forbid=" + repr(forbid)
        detail += "\n" + out[-1500:]
        print(f"[{status}] {name}: {detail}")
    else:
        print(f"[{status}] {name}")
    return ok


def run_until_signal(bin_dir, run_dir, name, wait=0.35, timeout=10.0,
                     markers=(), forbid=("FA",), expect_rc=None):
    p = subprocess.Popen(
        [str(bin_dir / name)], cwd=run_dir, text=True,
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
    )
    time.sleep(wait)
    p.send_signal(signal.SIGTERM)
    try:
        out, _ = p.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        p.kill()
        out, _ = p.communicate()
        print(f"[FAIL] {name}: did not stop on SIGTERM")
        return False
    ok = True
    if expect_rc is not None and p.returncode != expect_rc:
        ok = False
    for m in markers:
        if m not in out:
            ok = False
    for m in forbid:
        if m in out:
            ok = False
    if ok:
        print(f"[PASS] {name}")
        return True
    print(f"[FAIL] {name}: rc={p.returncode} expected={expect_rc}\n"
          f"{out[-1500:]}")
    return False


def main():
    ap = argparse.ArgumentParser()
    root = pathlib.Path(__file__).resolve().parents[3]
    ap.add_argument("--build-dir", default=str(root / "build" / "host"))
    args = ap.parse_args()
    build = pathlib.Path(args.build_dir)
    bin_dir = build / "bin"
    run_dir = build / "run"
    if not bin_dir.is_dir():
        print(f"missing {bin_dir}: run make -C tests/rp2350-unix-mixt/host")
        return 2
    shutil.rmtree(run_dir, ignore_errors=True)
    run_dir.mkdir(parents=True, exist_ok=True)
    clean_shm()
    npass = nfail = 0

    def record(ok):
        nonlocal npass, nfail
        if ok:
            npass += 1
        else:
            nfail += 1

    # finite apps: expected zero exit and markers
    finite = [
        ("big", 0, ("BIG: 0 failed",)),
        ("huge", 0, ("HUGE: 0 failed",)),
        ("oper", 0, ("add<float>(1.5, 2.25)   = 3.750",)),
        ("cppdemo", 0, ("cppdemo: failed checks = 0",)),
        ("cppeh", 0, ("cppeh: failed checks = 0",)),
        ("bigcpp", 0, ("BIGCPP: 24 checks, 0 failed",)),
        ("tpc", 42, ("received 10/10 OK",)),
        ("mat_arm", 0, ("PASS",)),
        ("mat_rv", 0, ("PASS",)),
        ("smp_mat_cpp", 0, ("[SMP-MAT] done:", "PASS", "0 check(s) failed")),
        ("uosapi", 0, ("failed checks = 0",)),
        ("files", 0, (" 0 failed",)),
    ]
    for name, rc, markers in finite:
        record(run(bin_dir, run_dir, name, expect_rc=rc, markers=markers,
                   timeout=120.0 if name.startswith("mat_") else 30.0))

    # fmap needs its data file (host equivalent of flash put)
    (run_dir / "FMAP.DAT").write_bytes(bytes((i * 13 + 5) & 0xFF for i in range(10000)))
    record(run(bin_dir, run_dir, "fmap", expect_rc=0, markers=("FMAP: 0 failed",)))

    # built-in finite/board-exit apps (Linux exit status is modulo 256)
    record(run(bin_dir, run_dir, "hello", expect_rc=0x101 & 0xFF,
               markers=("ASID=1 OK",)))
    record(run(bin_dir, run_dir, "hello_rv", expect_rc=0x901 & 0xFF,
               markers=("ASID=1 OK",)))
    record(run(bin_dir, run_dir, "quiet", expect_rc=0x701 & 0xFF))
    if (run_dir / "XXX.TXT").read_text() != "done!\n":
        print("[FAIL] quiet did not write XXX.TXT")
        nfail += 1
    else:
        print("[PASS] quiet wrote XXX.TXT")
        npass += 1
    record(run(bin_dir, run_dir, "quiet_rv", expect_rc=0x701 & 0xFF))
    if (run_dir / "XXX.TXT").read_text() != "done!\n":
        print("[FAIL] quiet_rv did not write XXX.TXT")
        nfail += 1
    else:
        print("[PASS] quiet_rv wrote XXX.TXT")
        npass += 1
    record(run(bin_dir, run_dir, "calc", expect_rc=0x301 & 0xFF,
               markers=("SUM=340 OK",)))
    record(run(bin_dir, run_dir, "case", stdin_data="AbC\n",
               expect_rc=0x801 & 0xFF, markers=("[CASE]", "aBc")))
    record(run(bin_dir, run_dir, "case_rv", stdin_data="AbC\n",
               expect_rc=0xC01 & 0xFF, markers=("[CASE-RV]", "aBc")))

    # two-process SHM pair prod/cons (both directions/duplicates)
    clean_shm()
    pprod = subprocess.Popen([str(bin_dir / "prod")], cwd=run_dir,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True)
    pcons = subprocess.Popen([str(bin_dir / "cons")], cwd=run_dir,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True)
    time.sleep(0.45)
    pprod.send_signal(signal.SIGTERM)
    pcons.send_signal(signal.SIGTERM)
    try:
        out_p, _ = pprod.communicate(timeout=10)
        out_c, _ = pcons.communicate(timeout=10)
        ok = ("[PROD]" in out_p and "[CONS]" in out_c and "OK" in out_c
              and "FA" not in out_c and pprod.returncode == (0x501 & 0xFF)
              and pcons.returncode == (0x601 & 0xFF))
    except subprocess.TimeoutExpired:
        pprod.kill(); pcons.kill(); out_p = out_c = ""; ok = False
    if ok:
        print("[PASS] prod + cons (SHM ipc0, ARM)")
    else:
        print("[FAIL] prod + cons (SHM ipc0, ARM)")
    record(ok)
    clean_shm()

    # RV prod/cons use sys_atomic_add in SHM
    clean_shm()
    pprod = subprocess.Popen([str(bin_dir / "prod_rv")], cwd=run_dir,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True)
    pcons = subprocess.Popen([str(bin_dir / "cons_rv")], cwd=run_dir,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True)
    time.sleep(0.45)
    pprod.send_signal(signal.SIGTERM)
    pcons.send_signal(signal.SIGTERM)
    try:
        out_p, _ = pprod.communicate(timeout=10)
        out_c, _ = pcons.communicate(timeout=10)
        ok = ("[PROD-RV]" in out_p and "[CONS-RV]" in out_c and "OK" in out_c
              and "FA" not in out_c and pprod.returncode == (0xB01 & 0xFF)
              and pcons.returncode == (0xA01 & 0xFF))
    except subprocess.TimeoutExpired:
        pprod.kill(); pcons.kill(); out_p = out_c = ""; ok = False
    if ok:
        print("[PASS] prod_rv + cons_rv (SHM ipc0, R-V)")
    else:
        print("[FAIL] prod_rv + cons_rv (SHM ipc0, R-V)")
    record(ok)
    clean_shm()

    # portable C++ SHM example: ARM producer -> RISC-V consumer loop,
    # exit when 'x' is sent or received in either direction.
    def finish_pair(a, b):
        try:
            a.stdin.close()
            b.stdin.close()
        except OSError:
            pass
        oa, _ = a.communicate(timeout=10)
        ob, _ = b.communicate(timeout=10)
        return oa, ob

    # 1) 'x' typed in the producer (send path)
    clean_shm()
    pcons = subprocess.Popen([str(bin_dir / "shm_cpp_cons_riscv")],
                             cwd=run_dir, stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True)
    pprod = subprocess.Popen([str(bin_dir / "shm_cpp_prod_arm")],
                             cwd=run_dir, stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True)
    time.sleep(0.45)
    pprod.stdin.write("x")
    pprod.stdin.flush()
    try:
        o_p, o_c = finish_pair(pprod, pcons)
        ok = (pprod.returncode == 0 and pcons.returncode == 0
              and "reply kind=1: 'ok, received'" in o_p
              and "sent reply 'ok, received'" in o_c
              and "reply kind=3: 'x'" in o_p
              and "sent reply 'x'" in o_c)
    except subprocess.TimeoutExpired:
        pprod.kill(); pcons.kill(); ok = False
    record(ok)
    print("[%s] shm_cpp loop + 'x' in producer (send path)"
          % ("PASS" if ok else "FAIL"))
    clean_shm()

    # 2) 'x' typed in the consumer (receive path -> reply 'x' -> producer exits)
    pcons = subprocess.Popen([str(bin_dir / "shm_cpp_cons_riscv")],
                             cwd=run_dir, stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True)
    pprod = subprocess.Popen([str(bin_dir / "shm_cpp_prod_arm")],
                             cwd=run_dir, stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True)
    time.sleep(0.45)
    pcons.stdin.write("x")
    pcons.stdin.flush()
    try:
        o_p, o_c = finish_pair(pprod, pcons)
        ok = (pprod.returncode == 0 and pcons.returncode == 0
              and "sent reply 'x'" in o_c
              and "reply kind=3: 'x'" in o_p)
    except subprocess.TimeoutExpired:
        pprod.kill(); pcons.kill(); ok = False
    record(ok)
    print("[%s] shm_cpp loop + 'x' in consumer (receive path)"
          % ("PASS" if ok else "FAIL"))
    clean_shm()

    # 3) consumer alone: short receive timeout replies "!ok, not received"
    #    repeatedly, then 'x' exits
    pcons = subprocess.Popen([str(bin_dir / "shm_cpp_cons_riscv"), "150"],
                             cwd=run_dir, stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True)
    time.sleep(0.45)
    pcons.stdin.write("x")
    pcons.stdin.flush()
    try:
        pcons.stdin.close()
        o_c, _ = pcons.communicate(timeout=10)
        ok = (pcons.returncode == 0
              and "sent reply '!ok, not received'" in o_c
              and "sent reply 'x'" in o_c)
    except subprocess.TimeoutExpired:
        pcons.kill(); ok = False
    record(ok)
    print("[%s] shm_cpp loop timeout reply + 'x' exit"
          % ("PASS" if ok else "FAIL"))
    clean_shm()

    # 4) delayed producer: consumer times out first, producer reads the
    #    timeout reply, then 'x' ends the loop
    pcons = subprocess.Popen([str(bin_dir / "shm_cpp_cons_riscv"), "300"],
                             cwd=run_dir, stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True)
    time.sleep(0.05)
    pprod = subprocess.Popen([str(bin_dir / "shm_cpp_prod_arm"), "800"],
                             cwd=run_dir, stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True)
    time.sleep(1.3)
    pprod.stdin.write("x")
    pprod.stdin.flush()
    try:
        o_p, o_c = finish_pair(pprod, pcons)
        ok = (pprod.returncode == 0 and pcons.returncode == 0
              and "reply kind=2: '!ok, not received'" in o_p
              and "sent reply '!ok, not received'" in o_c
              and "reply kind=3: 'x'" in o_p)
    except subprocess.TimeoutExpired:
        pprod.kill(); pcons.kill(); ok = False
    record(ok)
    print("[%s] shm_cpp delayed producer timeout reply + 'x' loop exit"
          % ("PASS" if ok else "FAIL"))
    clean_shm()

    # two-process tpc-split ping-pong
    clean_shm()
    tsnd = subprocess.Popen([str(bin_dir / "tsnd")], cwd=run_dir,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True)
    trcv = subprocess.Popen([str(bin_dir / "trcv")], cwd=run_dir,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True)
    try:
        o1, _ = tsnd.communicate(timeout=20)
        o2, _ = trcv.communicate(timeout=20)
        ok = ("10/10 rounds OK" in o1 and "10/10 rounds OK" in o2
              and tsnd.returncode == (0x30 + 10)
              and trcv.returncode == (0x40 + 10))
    except subprocess.TimeoutExpired:
        tsnd.kill(); trcv.kill(); ok = False
    record(ok)
    clean_shm()

    # long-running built-ins: send SIGTERM, expect clean exit/OK output
    record(run_until_signal(bin_dir, run_dir, "smpapp",
                            markers=("t0+t1 8MB OK",), expect_rc=0x401 & 0xFF))
    record(run_until_signal(bin_dir, run_dir, "smpapp_rv",
                            markers=("t0+t1 8MB OK",), expect_rc=0xE01 & 0xFF))
    record(run_until_signal(bin_dir, run_dir, "vmem",
                            markers=("16MB OK",), expect_rc=0x201 & 0xFF))
    record(run_until_signal(bin_dir, run_dir, "vmem_rv",
                            markers=("16MB OK",), expect_rc=0xD01 & 0xFF))

    # library test apps
    for name in ("myl", "pc", "cyc", "eh", "sh", "sa", "sb", "cb", "shx", "nl"):
        record(run(bin_dir, run_dir, name, expect_rc=0,
                   markers=("0 check(s) failed",)))
    record(run(bin_dir, run_dir, "alt", expect_rc=1, markers=("alt_id = 1",)))

    print(f"\nHost tests: {npass} passed, {nfail} failed")
    return 1 if nfail else 0


if __name__ == "__main__":
    sys.exit(main())
