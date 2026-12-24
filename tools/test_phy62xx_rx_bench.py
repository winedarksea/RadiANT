# SPDX-License-Identifier: Apache-2.0
"""The host side of radiant/port/phy62xx/rx_bench: what the scripts and the
image must agree on, and the A/B and wrong-value analysis on made-up runs."""

import contextlib
import importlib.util
import io
import json
import random
import re
import struct
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BENCH = ROOT / "radiant" / "port" / "phy62xx" / "rx_bench"
B1M = ROOT / "archive" / "spikes" / "ble1m_tx"
sys.path.insert(0, str(BENCH))

import pb_console as pc  # noqa: E402
import strap_ab as ab  # noqa: E402
from rx_settings import SETTINGS  # noqa: E402

# radiant/tests/phy62xx_rx_bench/src/test_core.c has the same two lists.
GOLDEN_NULL = bytes.fromhex("898C838881 8D8482 8A858B80808C8882 8B8A89848D838581".replace(" ", ""))
GOLDEN_BLE = bytes.fromhex("8B8D8A898C88 8A898D8C888B".replace(" ", ""))

CLEAN_LINE = "W 12 3 C 0012d687 78010a04ff0000140114507fb6 -61 -12 40 -"


def line(n, setting, outcome, t_us, payload, fixed=None):
    raw = "-" if outcome in "NU" else (b"\x78\x01\x0a" + payload + b"\x7f\xb6").hex()
    return (f"W {n} {setting} {outcome} {t_us & 0xFFFFFFFF:08x} {raw} -61 -12 40 "
            + (fixed.hex() if outcome == "R" else "-"))


def recording(rate, seed=1, blocks=200, stick_hears=0.93, wrong=(), settings=(6, 7)):
    """A strap at 246 ms a frame and what both ends print of it. rate: usable
    share by setting; wrong: window numbers whose accepted HR is off."""
    rng = random.Random(seed)
    block = [0, 0, 0, *settings]
    dealt = ab.deal(block, seed, blocks * len(block))
    lines, stick, t0 = [], [], 1_700_000_000.0
    for n, s in enumerate(dealt):
        t = n * 8070 / 32768
        beat = int(t * 1.2)
        payload = struct.pack("<BBHHBB", (n // 4 % 2) << 7, 0xFF, 0, beat * 853 & 0xFFFF,
                              beat & 0xFF, 72 + int(t) // 40 % 5)
        if rng.random() < stick_hears:
            stick.append([t0 + t + 0.004 + rng.random() * 0.003, payload.hex()])
        us = int((t + 4290) * 1e6)          # wraps five seconds in
        got = payload[:7] + bytes([payload[7] ^ 0x40]) if n in wrong else payload
        if n in wrong or rng.random() < rate[s]:
            o = "R" if n in wrong or rng.random() < 0.1 else "C"
            lines.append([t0 + t, line(n, s, o, us, got, got)])
        else:
            lines.append([t0 + t, line(n, s, rng.choice("XU"), us, payload)])
    return {"args": {"dev": 8265, "type": 0x78, "period": 8070, "seed": seed},
            "seconds": len(dealt) * 0.2463, "cut_short": None, "block": block, "dropped": [],
            "regs": {}, "rxstatus": ["RXSTATUS run=0 differs=0 lost_lines=0"],
            "lines": lines, "stick": stick}


class Agreement(unittest.TestCase):
    """The scripts against the C sources they talk to."""

    def test_the_settings_fit_the_images_list(self):
        text = (BENCH / "rxb_core.h").read_text(encoding="utf-8")
        allowed = {int(a, 16): int(b, 16) for a, b in
                   re.findall(r"\{0x([0-9A-F]{8})u, 0x([0-9A-F]{8})u\}", text)}
        self.assertEqual(8, len(allowed))
        self.assertLessEqual(len(SETTINGS), 10)
        self.assertEqual(list(range(1, len(SETTINGS) + 1)), [s.n for s in SETTINGS])
        for s in SETTINGS:
            self.assertEqual(0, s.mask & ~allowed[s.addr], s.name)
            self.assertEqual(0, s.value & ~s.mask, s.name)
            self.assertNotEqual(s.default, s.value, s.name)
            if s.default is not None:
                self.assertEqual(0, s.default & ~s.mask, s.name)
            self.assertTrue(s.source)

    def test_the_deal_is_the_images(self):
        half = [0x88 | i for i in range(6)]
        null = [0x80 | i for i in range(6)] + half
        self.assertEqual(GOLDEN_NULL, bytes(ab.deal(null, 20261216, 24)))
        self.assertEqual(GOLDEN_BLE, bytes(ab.deal(half, 20261216, 12)))
        c = (ROOT / "radiant/tests/phy62xx_rx_bench/src/test_core.c").read_text(encoding="utf-8")
        for name, want in (("golden_null", GOLDEN_NULL), ("golden_ble", GOLDEN_BLE)):
            body = re.search(name + r"\[\d+\] = \{([^}]*)\}", c).group(1)
            self.assertEqual(want, bytes(int(x, 16) for x in re.findall(r"0x\w\w", body)))

    def test_the_outcome_letters_are_the_images(self):
        text = (BENCH / "rxb_core.h").read_text(encoding="utf-8")
        self.assertIn('return "NUWAXTPRC"', text)

    def test_the_longest_block_fits_the_images_line(self):
        size = int(re.search(r"static char line\[(\d+)\]",
                             (BENCH / "main.c").read_text(encoding="utf-8")).group(1))
        self.assertLess(len("block " + " ".join(["0"] * 22 + [str(s.n) for s in SETTINGS])), size)


class Lines(unittest.TestCase):
    def test_a_clean_window(self):
        w = pc.parse_window(CLEAN_LINE)
        self.assertEqual((12, 3, "C", 0x12D687, -61, -12),
                         (w.n, w.setting, w.outcome, w.t_us, w.rssi, w.foff))
        self.assertEqual("04ff000014011450", w.payload.hex())
        self.assertIsNone(w.seq)

    def test_a_repaired_numbered_window(self):
        w = pc.parse_window("W 5 0 R 00000010 78010a04ff0000140114507fb6 -80 4 9 "
                            "0034128b0000ff78 4660 8b")
        self.assertEqual("0034128b0000ff78", w.payload.hex())
        self.assertEqual((0x1234, 0x8B), (w.seq, w.cond))

    def test_a_cut_or_contradicting_line_is_refused(self):
        for i in range(len(CLEAN_LINE)):
            self.assertIsNone(pc.parse_window(CLEAN_LINE[:i]), CLEAN_LINE[:i])
        self.assertIsNone(pc.parse_window(CLEAN_LINE.replace(" C ", " U ")))
        self.assertIsNone(pc.parse_window(CLEAN_LINE.replace(" C ", " R ")))
        self.assertIsNone(pc.parse_window("RXSTATUS run=1"))

    def test_the_clock_wraps_and_may_step_back(self):
        u = pc.Unwrap()
        self.assertEqual([0xFFFFFFF0, 0x100000010, 0x100000008, 0x100000100],
                         [u(t) for t in (0xFFFFFFF0, 0x10, 0x08, 0x100)])


class Analysis(unittest.TestCase):
    def setUp(self):
        self.addCleanup(setattr, ab, "PERMS", ab.PERMS)
        ab.PERMS = 800
    def run_on(self, *runs):
        with tempfile.TemporaryDirectory() as d:
            paths = []
            for i, r in enumerate(runs):
                paths.append(str(Path(d) / f"{i}.json"))
                Path(paths[-1]).write_text(json.dumps(r))
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                rc = ab.analyse(paths)
        return rc, out.getvalue()

    def row(self, text, name):
        return next(x for x in text.splitlines() if x.strip().startswith(name))

    def test_a_better_setting_needs_two_recordings(self):
        rate = {0: 0.8, 6: 0.95, 7: 0.8}
        rc, one = self.run_on(recording(rate, 1))
        self.assertEqual(0, rc, one)
        self.assertIn("confirm in a second", self.row(one, "offset+20k"))
        rc, two = self.run_on(recording(rate, 1), recording(rate, 2))
        self.assertEqual(0, rc, two)
        self.assertIn("KEEP", self.row(two, "offset+20k"))
        self.assertIn("leave", self.row(two, "offset+40k"))

    def test_settings_that_do_nothing_are_rarely_better(self):
        hits = 0
        for seed in range(1, 41):
            d = recording({0: 0.8, 6: 0.8, 7: 0.8}, seed, blocks=60)
            use = ab.compare_settings(ab.by_block([(d, ab.windows(d)[0])], "CR"), perms=400)
            hits += any(use[s][4] <= 0.05 / 2 for s in (6, 7))
        self.assertLessEqual(hits, 6)      # 5 % of 40 is 2

    def test_a_worse_minute_is_not_a_setting(self):
        # Every setting falls together halfway: the blocks keep that apart.
        a = recording({0: 0.95, 6: 0.95, 7: 0.95}, 3)
        b = recording({0: 0.4, 6: 0.4, 7: 0.4}, 3)
        half = len(a["lines"]) // 2
        a["lines"][half:] = b["lines"][half:]
        _, text = self.run_on(a)
        self.assertIn("leave", self.row(text, "offset+20k"))
        self.assertIn("leave", self.row(text, "offset+40k"))

    def test_one_wrong_heart_rate_fails(self):
        d = recording({0: 0.9, 6: 0.9, 7: 0.9}, 4, stick_hears=1.0, wrong=(500,))
        rc, text = self.run_on(d)
        self.assertEqual(1, rc, text)
        self.assertIn("window 500 R", text)
        self.assertIn("1 wrong HR", text)
        self.assertIn("FAIL: 1 wrong", text)

    def test_a_wrong_heart_rate_the_stick_missed_is_not_a_pass(self):
        d = recording({0: 0.9, 6: 0.9, 7: 0.9}, 4, stick_hears=1.0, wrong=(500,))
        del d["stick"][500]
        rc, text = self.run_on(d)
        self.assertEqual(2, rc, text)
        self.assertIn("the stick missed it", text)

    def test_no_stick_is_not_a_pass(self):
        d = recording({0: 0.9, 6: 0.9, 7: 0.9}, 4)
        d["stick"] = []
        rc, text = self.run_on(d)
        self.assertEqual(2, rc, text)

    def test_a_right_value_the_stick_missed_is_vouched_for(self):
        rc, text = self.run_on(recording({0: 0.9, 6: 0.9, 7: 0.9}, 5, stick_hears=0.8))
        self.assertEqual(0, rc, text)
        self.assertRegex(text, r"[1-9]\d* vouched")

    def test_misses_before_a_lost_lock_are_left_out(self):
        d = recording({0: 1.0, 6: 1.0, 7: 1.0}, 6, blocks=4)
        d["lines"] = d["lines"][:10] + [[0, line(n, 0, "U", n, b"")] for n in range(10, 18)] \
            + [[0, "LOST 18"]]
        ws, notes = ab.windows(d)
        self.assertEqual(10, len(ws))
        self.assertEqual(8, notes["before a lost lock"])

    def test_a_deal_that_is_not_the_seeds_is_refused(self):
        d = recording({0: 1.0, 6: 1.0, 7: 1.0}, 7, blocks=4)
        d["args"]["seed"] = 8
        with self.assertRaises(ValueError):
            ab.check_deal(d, ab.windows(d)[0])


class FakeImage:
    """rx_bench's console as main.c has it, with a window every read."""

    def __init__(self, windows=()):
        self.out, self.asked, self.windows, self.live = b"\r\nx\r\n", [], list(windows), False

    def say(self, *lines):
        self.out += "".join(x + "\r\n" for x in lines).encode()

    def write(self, data):
        for cmd in data.decode().split("\r")[:-1]:
            if not cmd:
                continue
            self.asked.append(cmd)
            if cmd == "rx stop":
                self.live = False
                self.say("RXSTATUS run=0 windows=3 differs=0 lost_lines=2", "COUNT 0 N=0 C=3")
            elif cmd.startswith("rx "):
                self.live = True
                self.say("ok rx dev 21177 type 0x78 block 0")
            elif cmd == "regs":
                self.say(*(f"REG {s.addr:08x} {s.default or 0:08x} bits ffffffff"
                           for s in SETTINGS))
            elif cmd.startswith("act"):
                run = cmd.startswith("act run")
                null = int(run and cmd.endswith("1"))
                self.say("TX dbm=5,0,-5,-10,-15,-20 txpower=3f,1f,a,4,2,1 board=phy62xx",
                         f"STATUS run={int(run)} null={null} acked=0 seq=7 queued=0/7 armed=0/7 "
                         "txev=7 err=0 ok=0/0 fail=0/0 rx=0/0 txlate=0 txfailed=0 txrefused=0")
            else:
                self.say("ok")

    def read(self, _n):
        if self.live and self.windows:
            self.say(self.windows.pop(0))
        if not self.out:
            time.sleep(0.005)
        got, self.out = self.out, b""
        return got

    def close(self):
        self.live = False


class ConsoleTest(unittest.TestCase):
    def test_programming_drops_what_the_chip_holds_already(self):
        img = FakeImage()
        con = pc.Console(img)
        con.quiet()
        _, block, dropped = ab.program(con, [2, 6], 3, 9)
        self.assertEqual(([0, 0, 0, 2, 6], []), (block, dropped))
        self.assertEqual(["set 2 0x40030050 0x1f 0x10", "set 6 0x400300b4 0xff0000 0x50000",
                          "block 0 0 0 2 6", "seed 9"], img.asked[-4:])
        real, img.say = img.say, None
        img.say = lambda *x: real(*(y.replace("400300b4 00000000", "400300b4 00050039")
                                    for y in x))
        _, block, dropped = ab.program(con, [2, 6], 3, 9)
        self.assertEqual(([0, 0, 0, 2], [6]), (block, dropped))

    def test_a_refusal_is_an_error(self):
        img = FakeImage()
        img.write = lambda _d: FakeImage.say(img, "bad setting")
        with self.assertRaises(RuntimeError):
            pc.Console(img).cmd("block 99")


class Adapter(unittest.TestCase):
    """archive/spikes/ble1m_tx/b1m_pb03f.py, on b1m_io.py's interfaces."""

    @classmethod
    def setUpClass(cls):
        sys.path.insert(0, str(B1M))
        if not importlib.util.find_spec("b1m_io"):
            raise unittest.SkipTest("b1m_io.py is not on this branch")
        import b1m_io
        import b1m_pb03f
        cls.io, cls.pb = b1m_io, b1m_pb03f

    def console(self, img):
        real = self.pb.Console
        self.pb.Console = lambda _where: real(img)
        self.addCleanup(setattr, self.pb, "Console", real)

    def test_two_receivers_share_the_windows(self):
        img = FakeImage([
            "W 0 0 C 00000000 78010a003412890000ff787fb6 -61 -12 40 - 4660 89",
            "W 1 0 R 000f4240 78010a003412890000ff787fb6 -61 -12 40 0035128a0000ff78 4661 8a",
            "W 2 0 X 001e8480 78010a003412890000ff787fb6 -61 -12 40 -",
            "W 3 0 U 001e8480 - 0 0 0 -", "LOST 4"])
        self.console(img)
        run, stop = self.io.Run(21177, 1, 0x3F), threading.Event()
        rx = [self.io.make_receiver(s, run, stop)
              for s in ("pb=pb03f:COM18", "pbc=pb03f-clean:COM18")]
        for r in rx:
            r.open()
        for r in rx:
            r.start()
            self.assertTrue(r.ready.wait(5))
        end = time.monotonic() + 5
        while img.windows and time.monotonic() < end:
            time.sleep(0.01)
        time.sleep(0.1)
        stop.set()
        for r in rx:
            r.join(10)
            self.assertIsNone(r.error)
        self.assertIn("rx 21177 0x78 0 8070 1", img.asked)
        self.assertEqual([[4660, 0x89, -61, 0, 0, 0], [4661, 0x8A, -61, 32768, 0, 1]],
                         [f[1:] for f in rx[0].frames])
        self.assertEqual([4660], [f[1] for f in rx[1].frames])
        self.assertEqual({"failed CRC": 1, "unheard": 1, "lost lock": 1, "lost_lines": 2},
                         rx[0].counts)

    def test_the_clean_view_needs_its_receiver(self):
        r = self.io.make_receiver("x=pb03f-clean:COM9", self.io.Run(1, 1, 1), threading.Event())
        with self.assertRaises(RuntimeError):
            r.open()

    def test_the_transmitter(self):
        img = FakeImage()
        self.console(img)
        tx = self.io.make_transmitter("pb03f:COM18")
        tx.open()
        tx.start(self.io.Run(21177, 20261216, 0x3F))
        self.assertIn("act run 21177 20261216 63 0", img.asked)
        self.assertEqual((1,), tx.modes)
        s = tx.stop()
        self.assertEqual([5, 0, -5, -10, -15, -20], s["dbm"])
        self.assertEqual((7, [0, 7]), (s["seq"], s["armed"]))
        tx.set_dbm([5, 0])
        with self.assertRaises(RuntimeError):
            tx.set_dbm([4, 0])
        with self.assertRaises(RuntimeError):
            tx.start(self.io.Run(21177, 1, 0x3F, acked=True))
        tx.start(self.io.Run(21177, 1, 0x3F, null=True))
        self.assertEqual((0, 1), tx.modes)
        tx.close()


if __name__ == "__main__":
    unittest.main()
