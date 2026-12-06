#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""A man in the middle for device provenance at the ANT serial level
(provenance package 7a; the design's bench item 7: "MITM at the serial
level, between dongle and relay, so the server cannot hear the real device
directly: unaltered passes, +10 % power fails").

    python tools/ant_provenance_mitm.py --inflate 10 < in.txt > out.txt

THIS IS THE MINIMAL VERSION (ruling R130): a few message transforms and an
offline filter over a recorded serial stream, nothing live. It models the
place a rider-side attacker sits - the serial stream between the ANT stick
and the relay (docs/radiant-provenance-spec.md 12.4: the relay and the game client
are untrusted) - but implements only these transforms of what such an
attacker could do:

  * inflate the legacy power the scorer reads (Bicycle Power page 0x10 and
    FE-C page 25: instantaneous power scaled, the accumulated power
    re-accumulated from scaled increments so the stream stays consistent);
  * drop every provenance session page (page 0xF5) the stick reports from
    the device, or flip one bit of each one's tag;
  * drop every request frame (page 0xF6) the host sends the stick.

Nothing else: no replay, delay or reordering, no selective or partial
drops, no forged or altered request frames, no change to pages in the other
direction. The live stick-to-relay bridge and the bench item 7 scenario
scripts are phase C's (package 7b), where hardware can test them.

What no attacker on that stream can do is the point of section 12: forge a
checkpoint, notice, echo, final page or signed close (it holds no key), so
the verified energy stays the device's while the scored energy is inflated,
and the race server's comparison (12.2.7) finds the mismatch. A dropped or
altered session page can only cost the rider verification (12.6), never
give it.

Input and output: one ANT serial message per line, prefixed with its
direction - "d <hex>" from the dongle to the host (what the stick reports
it received from the device), "h <hex>" from the host to the dongle (what
the relay sends, including the acknowledged request frames). Messages are
re-framed with a fresh checksum when changed.

Standard library only, plus the sibling modules.
"""

from __future__ import annotations

import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_wire as wire  # noqa: E402

PAGE_POWER_STANDARD = 0x10       # Bicycle Power, Standard Power Only
PAGE_FEC_TRAINER = 0x19          # FE-C page 25, Specific Trainer Data
PAGE_SESSION = 0xF5              # provenance session pages (12.3.7)
PAGE_REQUEST = 0xF6              # provenance request / response frames
FEC_INVALID_POWER = 0xFFF

DATA_IDS = (wire.MESG_BROADCAST_DATA_ID, wire.MESG_ACKNOWLEDGED_DATA_ID)

SESSION_MODES = ("pass", "drop", "flip")
REQUEST_MODES = ("pass", "drop")


class Mitm:
    """The transforms, per direction. `inflate_pct` scales legacy power
    (0 = unaltered); `session` is what happens to page 0xF5 from the device
    ("pass", "drop", or "flip": one tag bit flipped); `requests` to page
    0xF6 frames from the host ("pass" or "drop")."""

    def __init__(self, inflate_pct: float = 0.0, session: str = "pass",
                 requests: str = "pass"):
        if session not in SESSION_MODES or requests not in REQUEST_MODES:
            raise ValueError("session %r / requests %r" % (session, requests))
        self.scale = 1.0 + inflate_pct / 100.0
        self.session = session
        self.requests = requests
        # Per (channel, page): the device's last event count and
        # accumulated power, and the accumulator this side reports.
        self._acc = {}
        self.stats = {"inflated": 0, "session_dropped": 0,
                      "session_flipped": 0, "requests_dropped": 0}

    # ── legacy power ───────────────────────────────────────────────────────

    def _reaccumulate(self, key, event: int, acc: int) -> int:
        st = self._acc.get(key)
        if st is None:
            self._acc[key] = [event, acc, acc]
            return acc
        last_evt, last_acc, fake = st
        if event != last_evt:
            delta = (acc - last_acc) & 0xFFFF
            fake = (fake + int(round(delta * self.scale))) & 0xFFFF
        self._acc[key] = [event, acc, fake]
        return fake

    def _inflate(self, ch: int, d: bytearray) -> bool:
        if self.scale == 1.0:
            return False
        if d[0] == PAGE_POWER_STANDARD:
            acc = d[4] | (d[5] << 8)
            inst = d[6] | (d[7] << 8)
            fake = self._reaccumulate((ch, d[0]), d[1], acc)
            inst = min(int(round(inst * self.scale)), 0xFFFF)
            d[4], d[5] = fake & 0xFF, fake >> 8
            d[6], d[7] = inst & 0xFF, inst >> 8
            return True
        if d[0] == PAGE_FEC_TRAINER:
            inst = d[5] | ((d[6] & 0x0F) << 8)
            if inst == FEC_INVALID_POWER:
                return False
            acc = d[3] | (d[4] << 8)
            fake = self._reaccumulate((ch, d[0]), d[1], acc)
            inst = min(int(round(inst * self.scale)), FEC_INVALID_POWER - 1)
            d[3], d[4] = fake & 0xFF, fake >> 8
            d[5] = inst & 0xFF
            d[6] = (d[6] & 0xF0) | (inst >> 8)
            return True
        return False

    # ── the two directions ─────────────────────────────────────────────────

    def from_dongle(self, msg: bytes) -> list:
        """A message the stick sends the host. Returns the messages to pass
        on (none when dropped)."""
        un = wire.unframe(bytes(msg))
        if un is None or un[0] not in DATA_IDS or len(un[1]) < 9:
            return [bytes(msg)]
        msg_id, payload = un
        p = bytearray(payload)
        d = p[1:9]
        changed = False
        if d[0] == PAGE_SESSION:
            if self.session == "drop":
                self.stats["session_dropped"] += 1
                return []
            if self.session == "flip":
                d[7] ^= 0x01               # the tag's last byte (12.3.7)
                self.stats["session_flipped"] += 1
                changed = True
        elif self._inflate(p[0], d):
            self.stats["inflated"] += 1
            changed = True
        if not changed:
            return [bytes(msg)]
        p[1:9] = d
        return [wire.frame(msg_id, bytes(p))]

    def to_dongle(self, msg: bytes) -> list:
        """A message the host sends the stick (the relay's requests)."""
        un = wire.unframe(bytes(msg))
        if un is not None and un[0] in DATA_IDS and len(un[1]) >= 9 and \
                un[1][1] == PAGE_REQUEST and self.requests == "drop":
            self.stats["requests_dropped"] += 1
            return []
        return [bytes(msg)]


def filter_lines(mitm: Mitm, lines):
    """The offline filter: "d <hex>" / "h <hex>" lines in, the same out."""
    for line in lines:
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        way, _, hx = line.partition(" ")
        msg = bytes.fromhex(hx.strip())
        if way == "d":
            out = mitm.from_dongle(msg)
        elif way == "h":
            out = mitm.to_dongle(msg)
        else:
            raise ValueError("a line starts with 'd' or 'h', not %r" % way)
        for m in out:
            yield "%s %s" % (way, m.hex())


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--inflate", type=float, default=0.0,
                    help="scale legacy power by this percentage")
    ap.add_argument("--session", choices=SESSION_MODES, default="pass",
                    help="page 0xF5 from the device")
    ap.add_argument("--requests", choices=REQUEST_MODES, default="pass",
                    help="page 0xF6 frames from the host")
    args = ap.parse_args(argv)
    mitm = Mitm(args.inflate, args.session, args.requests)
    for out in filter_lines(mitm, sys.stdin):
        print(out)
    print("# %r" % mitm.stats, file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
