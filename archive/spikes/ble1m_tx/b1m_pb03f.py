# SPDX-License-Identifier: Apache-2.0
"""b1m.py's PB-03F: a receiver and a transmitter on radiant/port/phy62xx's
rx_bench image, which must already be loaded (rx_bench/README.md).

  --rx pb=pb03f:COM18            clean and repaired frames
  --rx pbc=pb03f-clean:COM18     beside it: the clean ones alone, from the same
                                 windows, to compare with a stick
  --tx pb03f:COM18               numbered pages; its power table is fixed
"""
from __future__ import annotations

import sys
from pathlib import Path

from b1m_io import (CLEAN, DEVICE_TYPE, PERIOD, REPAIRED, Receiver, Transmitter,
                    parse_status, receiver, transmitter)

sys.path.insert(0, str(Path(__file__).resolve().parents[3]
                       / "radiant" / "port" / "phy62xx" / "rx_bench"))
from pb_console import Console, Unwrap, fields, parse_window  # noqa: E402

WHAT = {"X": "failed CRC", "T": "refused after repair", "P": "implausible after repair",
        "A": "wrong type byte", "W": "outside the window", "U": "unheard", "N": "aborted"}


@receiver("pb03f")
class Pb03fRx(Receiver):
    opened: dict = {}          # port: the receiver that has it, for pb03f-clean

    def open(self):
        self.pb = Console(self.where)
        self.pb.quiet()
        self.pb.cmd("clear")   # the default registers in every window
        self.mirrors = []
        self.opened[self.where] = self

    def listen(self):
        self.pb.cmd(f"rx {self.cfg.dev} {DEVICE_TYPE:#x} 0 {PERIOD} 1", "ok rx")
        self.ready.set()
        clock = Unwrap()
        while not self.stop.is_set():
            for t, line in self.pb.lines(0.2):
                self.window(t, line, clock)

    def window(self, t, line, clock):
        w = parse_window(line)
        if w is None:
            if line.startswith("LOST"):
                self.count("lost lock")
            elif line.startswith("W "):
                self.count("cut lines")
            return
        us = clock(w.t_us)
        if w.outcome not in "CR":
            self.count(WHAT[w.outcome])
            return
        # b1m's own test of a page, as its ANT receiver makes it.
        if w.seq is None or w.payload[0] != 0 or not w.cond & 0x80:
            self.count("not a numbered page")
            return
        ticks = (us * 32768 // 1000000) & 0xFFFF
        status = CLEAN if w.outcome == "C" else REPAIRED
        self.frame(w.seq, w.cond, w.rssi, ticks, status=status, t=t)
        if status == CLEAN:
            for m in self.mirrors:
                m.frame(w.seq, w.cond, w.rssi, ticks, t=t)

    def close(self):
        self.opened.pop(self.where, None)
        try:
            s = fields(self.pb.cmd("rx stop", "RXSTATUS", 5.0)[-1])
            for k in ("lost_lines", "engine_lost", "differs"):
                if s.get(k):
                    self.count(k, s[k])
        finally:
            self.pb.close()


@receiver("pb03f-clean")
class Pb03fClean(Receiver):
    def open(self):
        main = Pb03fRx.opened.get(self.where)
        if main is None:
            raise RuntimeError(f"pb03f-clean:{self.where} needs --rx NAME=pb03f:{self.where} "
                               "before it")
        main.mirrors.append(self)

    def listen(self):
        self.ready.set()
        self.stop.wait()


@transmitter("pb03f")
class Pb03fTx(Transmitter):
    modes = (1,)               # the chip has Ble_1Mbit only

    def open(self):
        self.said = []
        self.pb = Console(self.where)
        self.pb.quiet()

    def _status(self, cmd):
        got = self.pb.cmd(cmd, "STATUS", 5.0)
        self.said += got
        s = parse_status("\n".join(got) + "\n")
        if s.get("null"):
            # Both labels leave this chip alike; b1m.py's check of a null run
            # is against the nRF's MODE register.
            s.pop("armed", None)
        return s

    def start(self, run):
        if run.acked:
            raise RuntimeError("pb03f: no acknowledged data")
        self.modes = (0, 1) if run.null else (1,)
        s = self._status(f"act run {run.dev} {run.seed} {run.mask} {int(run.null)}")
        if s.get("run") != 1:
            raise RuntimeError(f"pb03f: did not start: {self.said[-1]}")

    def status(self):
        return self._status("act status")

    def stop(self):
        return self._status("act stop")

    def set_dbm(self, dbm):
        have = self.status()["dbm"]
        if list(dbm) != have[:len(dbm)]:
            raise RuntimeError(f"pb03f: its power table is {have}, and fixed")

    def text(self):
        return "\n".join(self.said)

    def close(self):
        self.pb.close()
