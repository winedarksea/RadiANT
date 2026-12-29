# SPDX-License-Identifier: Apache-2.0
"""radiant/port/phy62xx/loader/ramload.py against a board played here: whatever
the board is at, and whatever the line loses, the image must end up running.

The board's stage 2 is stage2_core.h's protocol written again in Python; the C
itself is tested in radiant/tests/phy62xx_loader, with the same golden frames.
"""

import random
import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "radiant" / "port" / "phy62xx" / "loader"))

import ramload as rl  # noqa: E402

BYTE_S = 10 / 115200
TICK = 0.001
WDT_S = 2.0
LIFE_S = 1.5
GAP_S = 0.1
TAKE_GAP_S = 0.5        # getc_wait() in phy62xx_board.c, at its longest
BOOT_S = 0.3
WINDOW_S = 1.5

JT = bytes(range(256)) * 4
IMAGE = random.Random(1).randbytes(20000)
S2 = b"code " + rl.READY.encode() + bytes(100)
S2 += bytes(-len(S2) % 4)


class Board:
    """Time runs only in read(): as fast as the test can go."""

    def __init__(self, state="app", loader=True, spoil=None):
        self.deep = False       # its frames reach into the loader window
        self.hangs = False      # a loaded image hangs before its first line
        self.now, self.wire, self.line_free, self.out = 0.0, [], 0.0, b""
        self.flash_loader = loader
        self.spoil = spoil or (lambda n, b: bytes([b]))     # what arrives for byte n
        self.n = 0
        self.resets, self.started = 0, None
        self.ram, self.text, self.frame = {}, b"", b""
        self.has_q = True
        self.go(state)

    # ── pyserial's side
    @property
    def in_waiting(self):
        return len(self.out)

    def write(self, b):
        t = max(self.now, self.line_free)
        for c in b:
            t += BYTE_S
            self.wire.append((t, c))
        self.line_free = t

    def read(self, n):
        end = self.now + 0.05
        while not self.out and self.now < end:
            self.tick()
        got, self.out = self.out[:n], self.out[n:]
        return got

    def clock(self):
        return self.now

    # ── the board
    def say(self, s):
        self.out += s.encode() + b"\r\n"

    def go(self, state):
        self.state, self.since, self.fed, self.heard = state, self.now, self.now, self.now
        self.frame = b""

    def reset(self):
        self.resets += 1
        self.has_q = True
        self.text = b""
        self.go("boot")

    def tick(self):
        self.now += TICK
        while self.wire and self.wire[0][0] <= self.now:
            self.n += 1
            for c in self.spoil(self.n, self.wire.pop(0)[1]):
                self.byte(c)
        quiet = self.now - self.heard
        s = self.state
        if s in ("app", "start", "quiet", "radio_hangs", "take", "ram"):
            if s != "radio_hangs":
                self.fed = self.now
            if s == "start" and self.now - self.since > WINDOW_S:
                self.go("app")
            if s == "take" and quiet > TAKE_GAP_S:
                self.say("bad")
                self.go("quiet")
        elif s == "boot" and self.now - self.since > BOOT_S:
            self.go("start" if self.flash_loader else "app")
            self.has_q = self.flash_loader
            self.say("trainer: radio in 1500 ms, q stops first")
        elif s == "s2":
            if self.now - self.fed > LIFE_S:
                self.say("s2 reset")
                self.reset()
            elif self.frame and quiet > GAP_S:
                self.say("bad")
                self.frame = b""
        if self.state != "boot" and self.now - self.fed > WDT_S:
            self.reset()

    def byte(self, c):
        self.heard = self.now
        if self.state in ("app", "start", "quiet", "ram"):
            if c in b"\r\n":
                line, self.text = self.text.decode(errors="replace"), b""
                self.console(line)
            elif len(self.text) < 23:
                self.text += bytes([c])
        elif self.state == "take":
            self.taken += bytes([c])
            if len(self.taken) == self.want[0]:
                ok = sum(self.taken) == self.want[1]
                self.say("ok 0" if ok else "bad")
                self.intact = ok
                self.go("quiet")
        elif self.state == "s2":
            self.frame += bytes([c])
            self.whole()

    def whole(self):
        f = self.frame
        if len(f) < 12:
            return
        op, addr, n = struct.unpack_from("<III", f)
        if n > rl.DATA_MAX or len(f) != 16 + n or zlib.crc32(f[:-4]) != struct.unpack("<I", f[-4:])[0]:
            return              # "bad" once the line is silent
        self.frame = b""
        if op == rl.OP_STORE:
            self.ram.update(zip(range(addr, addr + n), f[12:-4]))
        else:
            mem = bytes(self.ram.get(a, 0xEE) for a in
                        [*range(rl.JT_START, rl.JT_START + rl.JT_SIZE),
                         *range(rl.IMAGE_START, rl.IMAGE_START + addr)])
            if op != rl.OP_GO or struct.pack("<I", zlib.crc32(mem)) != f[12:-4]:
                self.say("bad")
                return
            self.say("go")
            self.started = mem
            self.go("hung" if self.hangs else "ram")
            return
        self.fed = self.now
        self.say("ok")

    def console(self, line):
        if line == "R":
            self.reset()
        elif not self.has_q:
            if line:
                self.say("bad: rx <dev> <type>")
        elif line == "q":
            self.say("quiet, channels closed")
            self.go("quiet")
        elif self.state == "quiet" and line[:1] == "L" and self.deep:
            self.say("bad -2")
        elif self.state == "quiet" and line[:1] == "L":
            self.want = [int(x, 16) for x in line[1:].split()]
            if len(self.want) != 2 or self.want[0] < 8 or self.want[0] % 4:
                self.say("bad")
                return
            self.taken, self.intact = b"", False
            self.say("ready")
            self.go("take")
        elif self.state == "quiet" and line == "J":
            self.say("jump")
            if self.intact:
                self.say("")
                self.say(rl.READY)
                self.go("s2")
            else:
                self.say("bad")


def load(board, patience=90.0):
    log = []
    loader = rl.Loader(board, clock=board.clock, say=lambda *a: log.append(" ".join(map(str, a))))
    loader.load(S2, rl.frames(JT, IMAGE), patience)
    return log


class Ramload(unittest.TestCase):
    def assertRuns(self, board):
        self.assertEqual(board.state, "ram")
        self.assertEqual(board.started, JT + IMAGE)

    def test_clean(self):
        b = Board()
        load(b)
        self.assertRuns(b)
        self.assertEqual(b.resets, 0)
        self.assertLess(b.now, 5.0)

    def test_from_every_state(self):
        for state in ("app", "start", "boot", "quiet", "take", "s2", "radio_hangs", "ram", "hung"):
            for late in (0.0, 0.37, 0.71):      # the questions against the board's clock
                with self.subTest(state=state, late=late):
                    b = Board(state)
                    b.want, b.taken, b.intact = [600, 1], b"", False
                    while b.now < late:
                        b.tick()
                    load(b)
                    self.assertRuns(b)
                    self.assertLess(b.now, 15.0)

    def test_an_image_that_hangs_after_the_start(self):
        """It reads and feeds nothing: the watchdog brings back the flash's."""
        b = Board()
        b.hangs = True
        load(b)
        self.assertEqual(b.state, "hung")
        t = b.now
        while b.resets == 0 and b.now < t + 5.0:
            b.tick()
        self.assertAlmostEqual(b.now - t, WDT_S, delta=0.2)
        b.hangs = False
        load(b)
        self.assertRuns(b)

    def test_too_little_stack_on_the_board_is_said(self):
        b = Board()
        b.deep = True
        with self.assertRaises(SystemExit) as e:
            load(b)
        self.assertIn("stack", str(e.exception))
        self.assertLess(b.now, 10.0, "asking again cannot help")

    def test_giving_up_blames_the_step_that_failed(self):
        """A console answered every time: not "no console answered q"."""
        b = Board()
        b.spoil = lambda n, c: b"" if c == ord("J") else bytes([c])
        with self.assertRaises(SystemExit) as e:
            load(b, patience=20.0)
        self.assertIn("the stage 2 did not start", str(e.exception))

    def test_ram_image_without_the_loader(self):
        """rx_bench and spectrum_tx know R, not q."""
        b = Board("ram")
        b.has_q = False
        load(b)
        self.assertRuns(b)
        self.assertEqual(b.resets, 1)

    def test_stopped_anywhere_and_started_again(self):
        """This program is killed at some byte: the next one gets in."""
        total = Board()
        load(total)
        for cut in [*range(5, 720, 31), *range(720, total.n, 1777)]:
            with self.subTest(cut=cut):
                b = Board()
                write, sent = b.write, [0]

                def limited(data):
                    write(data[:cut - sent[0]])
                    sent[0] += len(data)
                    if sent[0] >= cut:
                        raise KeyboardInterrupt

                b.write = limited
                with self.assertRaises(KeyboardInterrupt):
                    load(b)
                b.write = write
                load(b)
                self.assertRuns(b)

    def test_a_wrong_byte_and_a_lost_one(self):
        for spoiled in (b"\x00\x00", b""):      # one too many, one too few
            for at in (3, 200, 900, 1300, 5000, 5001, 5002, 15000):
                with self.subTest(at=at, spoiled=spoiled):
                    b = Board(spoil=lambda n, c: spoiled if n == at else bytes([c]))
                    load(b)
                    self.assertRuns(b)
                    self.assertEqual(b.resets, 0, "one byte is not worth a reset")

    def test_a_bad_line(self):
        rng = random.Random(7)
        b = Board(spoil=lambda n, c: b"" if rng.random() < 3e-4 else bytes([c]))
        load(b)
        self.assertRuns(b)

    def test_the_board_falls_silent_mid_load(self):
        """5 s in which nothing arrives: the stage 2 resets, and it starts again."""
        b = Board()
        b.spoil = lambda n, c: b"" if 6.0 > b.now > 1.0 else bytes([c])
        log = load(b)
        self.assertRuns(b)
        self.assertGreaterEqual(b.resets, 1)
        self.assertTrue(any("again from the start" in x for x in log))

    def test_ram_that_lost_a_frame_is_not_started(self):
        """An ok that was not for this frame: the start is refused, not run."""
        b, first = Board(), []

        class Forgets(dict):
            def update(self, pairs):
                pairs = list(pairs)
                if pairs[0][0] == rl.IMAGE_START + 1024 and not first:
                    first.append(1)
                    return
                super().update(pairs)

        b.ram = Forgets()
        log = load(b)
        self.assertRuns(b)
        self.assertTrue(any(x.startswith("start was not taken") for x in log))

    def test_nobody_there(self):
        b = Board("app")
        b.spoil = lambda n, c: b""
        with self.assertRaises(SystemExit) as e:
            load(b, patience=10.0)
        self.assertIn("unplug", str(e.exception))
        self.assertLess(b.now, 12.0)


# radiant/tests/phy62xx_loader/src/main.c has the same bytes.
GOLDEN_STORE = "53324653 3818ff1f 08000000 0102030405060708 fbceb760"
GOLDEN_GO = "53324647 08000000 04000000 ee895682 e97adba5"


class Files(unittest.TestCase):
    def test_golden_frames(self):
        got = rl.frames(bytes(0x400), bytes(range(1, 9)))
        self.assertEqual([w for w, _ in got], ["1fff0000", "1fff0200", "1fff1838", "start"])
        self.assertEqual(got[2][1].hex(), GOLDEN_STORE.replace(" ", ""))
        self.assertEqual(got[3][1].hex(), GOLDEN_GO.replace(" ", ""))

    def test_the_numbers_are_the_boards(self):
        here = ROOT / "radiant/port/phy62xx/loader"
        core = (here / "stage2_core.h").read_text(encoding="utf-8")
        ld = (here / "phy62xx_loader.ld").read_text(encoding="utf-8")
        for text in (f"0x{rl.OP_STORE:08x}u", f"0x{rl.OP_GO:08x}u", f"0x{rl.JT_START:08x}u",
                     f"0x{rl.JT_SIZE:x}u", f"0x{rl.IMAGE_START:08x}u",
                     f"S2_DATA_MAX {rl.DATA_MAX}u", rl.READY):
            self.assertIn(text, core)
        self.assertIn(f"window = 0x{rl.WINDOW:08x};", ld)
        self.assertIn(f"SIZE = 0x{rl.WINDOW_SIZE:x};", ld)

    def elf(self, parts):
        """An ELF32 with these (address, bytes)."""
        at = 52 + 32 * len(parts)
        head = b"\x7fELF\x01\x01\x01" + bytes(9) + struct.pack(
            "<HHIIIIIHHHHHH", 2, 40, 1, 0, 52, 0, 0, 52, 32, len(parts), 0, 0, 0)
        ph, body = b"", b""
        for a, b in parts:
            ph += struct.pack("<IIIIIIII", 1, at + len(body), a, a, len(b), len(b), 5, 4)
            body += b
        with tempfile.NamedTemporaryFile(suffix=".elf", delete=False) as f:
            f.write(head + ph + body)
        self.addCleanup(Path(f.name).unlink)
        return f.name

    def test_image(self):
        jt, image = rl.image_of(self.elf([(rl.JT_START + 4, b"\x11"), (rl.IMAGE_START, b"abc"),
                                          (rl.IMAGE_START + 8, b"de")]))
        self.assertEqual(jt, b"\0\0\0\0\x11" + bytes(0x3FB))
        self.assertEqual(image, b"abc\0\0\0\0\0de\0\0")
        for a, b in ((rl.WINDOW - 2, b"abc"), (rl.JT_START + 0x400, b"a"), (0x11000000, b"a")):
            with self.assertRaises(SystemExit):
                rl.image_of(self.elf([(rl.IMAGE_START, b"abcd"), (a, b)]))
        with self.assertRaises(SystemExit):
            rl.image_of(self.elf([(rl.IMAGE_START + 4, b"abcd")]))

    def test_a_cut_file_is_refused(self):
        """Its slices are short, and a CRC over them would still fit."""
        path = Path(self.elf([(rl.IMAGE_START, bytes(64)), (rl.IMAGE_START + 64, bytes(64))]))
        whole = path.read_bytes()
        rl.image_of(path)
        for n in (len(whole) - 1, len(whole) - 64, 52 + 32 + 8, 40):
            path.write_bytes(whole[:n])
            with self.subTest(n=n), self.assertRaises(SystemExit):
                rl.image_of(path)

    def test_an_old_stage2_is_refused(self):
        """It would wait for ever, and only the button would help."""
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "s2.bin"
            p.write_bytes(b"\r\ns2 ready\r\n" + bytes(400))
            with self.assertRaises(SystemExit):
                rl.stage2_of(p)
            p.write_bytes(S2)
            self.assertEqual(rl.stage2_of(p), S2)


if __name__ == "__main__":
    unittest.main()
