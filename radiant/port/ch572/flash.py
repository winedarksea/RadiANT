# SPDX-License-Identifier: Apache-2.0
"""Flash a CH572 over its own USB cable, with no button (README.md, "No button").

    python flash.py app.bin [--expect TEXT | --no-console]
    python flash.py --install ch572_loader.hex --wchisp <wchisp>

The first form talks to our resident loader over the USB serial port. An app
that is running is asked to make way for it with a 1200 baud touch, whether it
answers on the console or not. --no-console is for a new app built without one:
it cannot say what it is, so it is watched instead, until it has stayed on USB
for 7 s or the loader is back. The exit code is 0 when done, 1 when it failed,
and 3 when a --no-console app could not be confirmed to run.

--install puts the resident loader itself on a board, through the chip's ROM
bootloader: start it, then hold DOWNLOAD while plugging the board in. It only
runs wchisp's `flash`. Nothing here writes the chip's configuration bits, which
could close that bootloader for good.
"""

import argparse
import subprocess
import sys
import time
import zlib

import serial
from serial.tools import list_ports

VID, PID, SERIAL = 0x1209, 0x0001, "RADIANTCH572"
APP_BASE, APP_MAGIC = 0x2000, b"RAPP"
LOADER = "ok ch572 loader"
# The last 4 KB of the 240 are not an app's: ch572_store.c.
FLASH_SIZE, SECTOR, PAGE = 0x3B000, 4096, 256


# --no-console: how long the new app is watched, and how long its port must stay
# to count. A bad start lasts under 5 s (CH572_HEALTHY_MS), so none stays 7 s.
# Three bad starts, some 15 s, bring the loader back.
WATCH_S, STAYS_S = 19.0, 7.0
UNCONFIRMED = 3


class Failed(Exception):
    pass


class Unconfirmed(Exception):
    pass


def find_console():
    for p in list_ports.comports():
        if p.vid == VID and p.pid == PID and (p.serial_number or "").upper() == SERIAL:
            return p.device
    return None


def wait_console(present, timeout):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        port = find_console()
        if bool(port) == present:
            return port or True
        time.sleep(0.05)
    return None


def open_console(port, timeout=5.0):
    """Windows lists a port a moment before it can be opened."""
    end = time.monotonic() + timeout
    while True:
        try:
            s = serial.Serial(port, 115200, timeout=0.05)
            s.reset_input_buffer()
            return s
        except serial.SerialException:
            if time.monotonic() > end:
                raise
            time.sleep(0.1)


def ask(s, line, want, timeout=2.0, data=b""):
    """Send one line and return the first answer line that starts with or, for
    a text of more than one word, holds one of `want`."""
    s.write(line.encode() + b"\r" + data)
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        got = s.readline().decode(errors="replace").strip()
        if any(got.startswith(w) or (" " in w and w in got) for w in want):
            return got
    raise Failed(f"'{line}': no answer")


def status(timeout=15):
    port = wait_console(True, timeout)
    if not port:
        raise Failed("no CH572 console found")
    with open_console(port) as s:
        return port, ask(s, "s", [LOADER, "ch572 ", "tt 0x"])


def touch(port):
    """Open at 1200 baud and drop DTR: the app goes to the loader."""
    s = serial.Serial()
    s.port, s.baudrate, s.dtr = port, 1200, True
    s.open()
    time.sleep(0.05)
    try:
        s.dtr = False
        s.close()
    except (serial.SerialException, OSError):
        pass  # it left before the port was closed


def silent_status(timeout=15):
    """status(), or (port, "") for an app that answers nothing."""
    try:
        return status(timeout)
    except Failed:
        port = find_console()
        if not port:
            raise
        return port, ""


def says_loader(port):
    """True or False by what the port answers to `s`; None if it could not be
    asked."""
    try:
        with open_console(port, 0.5) as s:
            return ask(s, "s", [LOADER], timeout=0.5).startswith(LOADER)
    except Failed:
        return False  # it answers nothing, as an app without a console
    except (serial.SerialException, OSError):
        return None


def watch_silent():
    """The port of a new app without a console once it has stayed, or Failed if
    the loader came back, or Unconfirmed."""
    end = time.monotonic() + WATCH_S
    since = None
    while time.monotonic() < end:
        port = find_console()
        new = port and since is None
        if new:
            since = time.monotonic()
        elif not port:
            since = None
        stayed = bool(port) and time.monotonic() - since >= STAYS_S
        if new or stayed:
            loader = says_loader(port)
            if loader:
                raise Failed(f"{port}: the loader is back: the new app does not run")
            if stayed:
                if loader is False:
                    return port
                since = None
        time.sleep(0.05)
    raise Unconfirmed(
        f"the new app never stayed on USB for {STAYS_S:.0f} s: it is written, "
        "but it may not be running"
    )


def to_loader():
    port, got = silent_status()
    if not got.startswith(LOADER):
        touch(port)
        if not wait_console(False, 5):
            raise Failed(f"{port} is still there: the app did not act on the touch")
        port, got = status()
        if not got.startswith(LOADER):
            raise Failed(f"the app came back, not the loader: {got}")
    return port, got


def write_app(s, app):
    def ok(line, **kw):
        got = ask(s, line, ["ok", "no"], **kw)
        if not got.startswith("ok"):
            raise Failed(f"'{line}': {got}")
        return got

    def page(at):
        d = app[at : at + PAGE]
        ok(f"W {APP_BASE + at:x} {len(d):x} {zlib.crc32(d):x}", data=d)

    # The first sector first and the first page last: from the first erase to
    # the last write there is no app, so an interrupted run stays in the loader.
    for at in range(0, len(app), SECTOR):
        ok(f"E {APP_BASE + at:x}")
    for at in range(PAGE, len(app), PAGE):
        page(at)
    page(0)
    got = ok(f"C {APP_BASE:x} {len(app):x}", timeout=10)
    if int(got.split()[1], 16) != zlib.crc32(app):
        raise Failed(f"CRC differs after the write: {got}")
    ok("G")


def flash(path, expect=None, no_console=False):
    with open(path, "rb") as f:
        app = f.read()
    if app[4:8] != APP_MAGIC:
        raise Failed(f"{path} is not an app for the resident loader (give the .bin)")
    if len(app) > FLASH_SIZE - APP_BASE:
        raise Failed(f"{path} is too large")
    app += b"\xff" * (-len(app) % 4)  # the flash takes whole words
    port, got = to_loader()
    print(f"{port}: {got}", flush=True)
    with open_console(port) as s:
        write_app(s, app)
    wait_console(False, 5)
    if no_console:
        print(f"{watch_silent()}: the new app answers nothing, as built", flush=True)
        return
    port, got = status()
    if got.startswith(LOADER) or (expect and expect not in got):
        raise Failed(f"{port}: not the new app: {got}")
    print(f"{port}: {got}", flush=True)


def install(path, wchisp, wait):
    print("hold DOWNLOAD while plugging the board in", flush=True)
    if subprocess.run([wchisp, "--usb", "--retry", str(wait), "flash", path]).returncode != 0:
        raise Failed("wchisp failed")
    port, got = status()
    if not got.startswith(LOADER):
        raise Failed(f"{port}: not the loader: {got}")
    print(f"{port}: {got}", flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("app", nargs="?", help="the app's .bin")
    ap.add_argument("--expect", help="text the new app's `s` must hold")
    ap.add_argument("--no-console", action="store_true", help="the new app has no console")
    ap.add_argument("--install", metavar="HEX", help="put the resident loader on the board")
    ap.add_argument("--wchisp", default="wchisp", help="the wchisp program, for --install")
    ap.add_argument("--wait", type=int, default=120, help="seconds --install waits for the board")
    a = ap.parse_args()
    if bool(a.app) == bool(a.install):
        ap.error("give an app, or --install")
    if a.expect and a.no_console:
        ap.error("an app without a console cannot be asked for --expect")
    t0 = time.monotonic()
    try:
        if a.install:
            install(a.install, a.wchisp, a.wait)
        else:
            flash(a.app, a.expect, a.no_console)
    except Unconfirmed as e:
        print(f"NOT CONFIRMED: {e}", file=sys.stderr)
        sys.exit(UNCONFIRMED)
    except (Failed, serial.SerialException) as e:
        sys.exit(f"FAILED: {e}")
    print(f"done in {time.monotonic() - t0:.1f} s")


if __name__ == "__main__":
    main()
