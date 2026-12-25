# SPDX-License-Identifier: Apache-2.0
"""Does a CH572 always come back to its loader, with no button? Flashes images
that are broken on purpose (bringup/main.c, BRINGUP_BREAK) and a good one after
each. About 90 s.

    python recovery.py good.bin fault.bin hang.bin nousb.bin
"""

import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
import flash as f  # noqa: E402


def put(path):
    """Flash without waiting for the app: it may never answer."""
    app = open(path, "rb").read()
    app += b"\xff" * (-len(app) % 4)
    port, _ = f.to_loader()
    with f.open_console(port) as s:
        f.write_app(s, app)
    f.wait_console(False, 5)


def back(why, timeout):
    """Wait for the loader and the reason it gives."""
    t0 = time.monotonic()
    while time.monotonic() - t0 < timeout:
        try:
            _, got = f.status(2)
        except (f.Failed, f.serial.SerialException):
            continue
        if got.startswith(f.LOADER) and f"why {why}," in got:
            return time.monotonic() - t0
        time.sleep(0.2)
    raise f.Failed(f"no loader with 'why {why}' in {timeout} s")


def command(c, expect, timeout=8):
    port, _ = f.status()
    with f.open_console(port) as s:
        s.write(c.encode() + b"\r")
        time.sleep(0.05)
    f.wait_console(False, 5)
    _, got = f.status(timeout)
    if expect not in got:
        raise f.Failed(f"after {c}: {got}")


def main():
    good, fault, hang, nousb = sys.argv[1:]

    def run(name, what):
        t0 = time.monotonic()
        try:
            note = what()
            print(f"PASS {name} ({time.monotonic() - t0:.1f} s) {note or ''}", flush=True)
            return True
        except (f.Failed, f.serial.SerialException, subprocess.SubprocessError) as e:
            print(f"FAIL {name}: {e}", flush=True)
            return False

    def bad(path, why, timeout):
        put(path)
        t = back(why, timeout)
        f.flash(good)
        return f"loader back after {t:.1f} s, then a good image went on"

    def cut():
        """Stop a transfer half way, three times at different points."""
        for delay in (0.75, 0.9, 1.05):
            f.flash(good)
            p = subprocess.Popen([sys.executable, os.path.join(HERE, "..", "flash.py"), hang])
            time.sleep(delay)
            p.kill()
            p.wait()
            time.sleep(1.5)
            _, got = f.status()
            print(f"  cut at {delay} s: {got}", flush=True)
        f.flash(good)

    ok = [
        run("good image", lambda: f.flash(good)),
        run("reset", lambda: command("R", "start 0")),
        run("fault while running", lambda: command("F", "start 0")),
        run("watchdog", lambda: command("H", "start 2")),
        run("image that faults at once", lambda: bad(fault, 3, 20)),
        run("image that hangs at once", lambda: bad(hang, 3, 30)),
        run("image without USB", lambda: bad(nousb, 2, 30)),
        run("transfer cut short", cut),
    ]
    print(f"{sum(ok)}/{len(ok)} passed")
    sys.exit(0 if all(ok) else 1)


if __name__ == "__main__":
    main()
