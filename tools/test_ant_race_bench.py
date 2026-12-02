#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests for tools/ant_race_bench.py's offline half (no hardware).

    python -m unittest tools.test_ant_race_bench   (from the repo root)

The replay link drives the real relay from recorded stick messages exactly
as UsbLink does from a live stick (broadcasts forwarded, an acknowledged
transfer finished by its terminal event, a recorded timeout honoured), and
a MITM-inflated recording keeps one line per line, so it can be replayed
against the original sidecar.
"""

from __future__ import annotations

import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_mitm as mitm  # noqa: E402
import ant_race_bench as bench  # noqa: E402
import ant_race_relay as relay  # noqa: E402
import ant_wire as wire  # noqa: E402

SPEC = relay.parse_chan("0x0B:4244:5", 0)


def bcast(page8):
    return wire.frame(wire.MESG_BROADCAST_DATA_ID, bytes([0]) + bytes(page8))


def event(code):
    return wire.frame(wire.MESG_RESPONSE_EVENT_ID,
                      bytes([0, wire.MESG_EVENT_ID, code]))


class TestReplayLink(unittest.TestCase):
    def setUp(self):
        self.link = bench.ReplayLink([SPEC])
        self.server, self.scorer = [], []
        self.relay = relay.Relay(bytes(16), self.link, self.server.append,
                                 self.scorer.append, clock=lambda: 1000)
        self.relay.hello_server()
        self.relay.hello_scorer()

    def test_broadcasts_split_between_server_and_scorer(self):
        self.link.feed(bcast([0x10, 1, 90, 0xFF, 0x10, 0, 200, 0]))
        self.link.feed(bcast([pv.PAGE_SESSION] + [0] * 7))
        self.link.pump(0)
        self.assertEqual(self.relay.stats.pages, 1)
        self.assertEqual(self.relay.stats.rx, 1)

    def test_acked_transfer_finishes_on_its_event_or_timeout(self):
        results = []
        self.link.send_acked(SPEC.channel, bytes(8), results.append)
        self.assertEqual(len(self.link.writes), 1)
        self.link.feed(event(wire.EVENT_TRANSFER_TX_FAILED))
        self.link.pump(0)
        self.assertEqual(len(self.link.writes), 2)        # written again
        self.link.feed(event(wire.EVENT_TRANSFER_TX_COMPLETED))
        self.link.pump(0)
        self.assertEqual(results, [relay.ACKED])
        self.link.send_acked(SPEC.channel, bytes(8), results.append)
        self.link.timeout(0)
        self.assertEqual(results, [relay.ACKED, relay.FAILED])


class TestRecording(unittest.TestCase):
    def test_inflation_keeps_one_line_per_line(self):
        rec = bench.Recorder()
        rec.ticks.append(bench.BASE_US)
        for i in range(4):
            body = bytes([0, 0x10, i, 90, 0xFF, i * 10, 0, 200, 0])
            rec.d(wire.MESG_BROADCAST_DATA_ID, body)
        rec.h(wire.frame(wire.MESG_ACKNOWLEDGED_DATA_ID, bytes(9)))
        out = list(mitm.filter_lines(mitm.Mitm(10.0), rec.lines))
        self.assertEqual(len(out), len(rec.lines))
        self.assertNotEqual(out[1], rec.lines[1])          # power scaled
        self.assertEqual(out[-1], rec.lines[-1])           # host line kept


if __name__ == "__main__":
    unittest.main()
