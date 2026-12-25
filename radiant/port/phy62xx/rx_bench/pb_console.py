# SPDX-License-Identifier: Apache-2.0
"""rx_bench's serial console: commands, and its lines parsed."""
from __future__ import annotations

import re
import time
from dataclasses import dataclass

WINDOW = re.compile(
    r"W (\d+) (\d+) ([NUWAXTPRC]) ([0-9a-f]{8}) ([0-9a-f]{26}|-) (-?\d+) (-?\d+) (\d+) "
    r"([0-9a-f]{16}|-)(?: (\d+) ([0-9a-f]{2}))?")


@dataclass
class Window:
    n: int
    setting: int
    outcome: str           # C clean, R repaired, the rest lost: rxb_core.h
    t_us: int              # 32 bits
    raw: bytes             # type, trans type, control, d0..d7, CRC
    payload: bytes         # what the stack delivered, or empty
    rssi: int
    foff: int
    seq: int | None = None
    cond: int | None = None


def parse_window(line: str) -> Window | None:
    """None for any other line, and for one that is cut or contradicts itself."""
    m = WINDOW.fullmatch(line.strip())
    if not m:
        return None
    n, cfg, o, t, raw, rssi, foff, _carrier, fixed, seq, cond = m.groups()
    raw = b"" if raw == "-" else bytes.fromhex(raw)
    fixed = b"" if fixed == "-" else bytes.fromhex(fixed)
    if bool(raw) != (o not in "NU") or bool(fixed) != (o == "R"):
        return None
    return Window(int(n), int(cfg), o, int(t, 16), raw, raw[3:11] if o == "C" else fixed,
                  int(rssi), int(foff), None if seq is None else int(seq),
                  None if cond is None else int(cond, 16))


def fields(line: str) -> dict:
    """{name: number} of a STATUS, RXSTATUS or COUNT line."""
    return {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)(?=\s|$)", line)}


class Unwrap:
    """The chip's 32-bit microseconds, without the wrap at 71 minutes."""

    def __init__(self):
        self.last = None

    def __call__(self, t: int) -> int:
        if self.last is None:
            self.last = t
        else:
            self.last += ((t - self.last + 0x80000000) & 0xFFFFFFFF) - 0x80000000
        return self.last


class Console:
    """One thread at a time may use it."""

    def __init__(self, port):
        """port: a name, or an object with read, write and close."""
        if isinstance(port, str):
            import serial
            port = serial.Serial(port, 115200, timeout=0.05)
        self.s = port
        self.buf = b""
        self.held = []         # read with a command's answer, after it

    def lines(self, secs: float):
        """[(arrival, line)] of the next `secs` seconds, or sooner."""
        out, self.held = self.held, []
        end = time.monotonic() + secs
        while not out and time.monotonic() < end:
            self.buf += self.s.read(4096)
            now = time.time()
            while b"\n" in self.buf:
                line, self.buf = self.buf.split(b"\n", 1)
                text = line.decode(errors="replace").strip()
                if text:
                    out.append((now, text))
        return out

    def send(self, line: str):
        self.s.write((line + "\r").encode())

    def cmd(self, line: str, want: str = "ok", secs: float = 3.0) -> list[str]:
        """Send it; every line up to the one that starts with `want`."""
        self.send(line)
        got, end = [], time.monotonic() + secs
        while time.monotonic() < end:
            some = self.lines(0.1)
            for i, (_, text) in enumerate(some):
                got.append(text)
                self.held = some[i + 1:]
                if text.startswith("bad"):
                    raise RuntimeError(f"{line!r}: {text}")
                if text.startswith(want):
                    return got
        raise RuntimeError(f"{line!r}: no {want!r} in {got[-3:]} "
                           "(is rx_bench loaded? rx_bench/README.md)")

    def quiet(self):
        """Stop whatever runs, and end any half-typed line."""
        self.send("")
        end = time.monotonic() + 0.3
        while time.monotonic() < end:
            self.lines(0.1)    # the answer to that half-typed line, if any
        self.cmd("rx stop", "RXSTATUS", 5.0)
        self.cmd("act stop", "STATUS", 5.0)
        # `rx stop` prints one COUNT line per setting after its RXSTATUS;
        # they are gone by the time `act stop` has answered.

    def close(self):
        self.s.close()
