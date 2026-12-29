#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room, ours (loader/README.md).
"""Load a PHY62xx image into RAM through an image's console and run it.

Nothing is written to flash: a reset brings back the image in flash.

  python ramload.py COM18 build/pb03f_ble_bench/ble_bench.elf \
      --stage2 build/pb03f_ble_bench/phy62xx_stage2.bin [--watch 5] [--cmd s]
  python ramload.py --dry build/pb03f_ble_bench/ble_bench.elf --stage2 ...

Steps: `q` (the image goes quiet and closes its channels), `L <len> <sum>` and
the stage 2's bytes into the loader window, `J` to start it, then the image in
frames of 512 bytes, each with a CRC and sent again if it was refused, then the
start with the CRC of the whole image (stage2_core.h).

It may be started, stopped and started again at any time: whatever the board is
at, it asks until a console answers, for --patience seconds. README.md here has
the table. --dry prints what would be sent and touches no port.
"""
import argparse
import struct
import sys
import time
import zlib

JT_START = 0x1FFF0000       # these four: stage2_core.h, phy62xx_loader.ld
JT_SIZE = 0x400
IMAGE_START = 0x1FFF1838
WINDOW = 0x1FFFF980
WINDOW_SIZE = 0x280

OP_STORE = 0x53463253
OP_GO = 0x47463253
DATA_MAX = 512
READY = "s2 ready 2"        # the 2 is the protocol

ASK_S = 1.0         # between two questions: longer than any wait for a byte on
                    # the board, shorter than the trainers' 1.5 s start window
REPLY_S = 0.7       # a frame takes 46 ms, and "bad" 0.1 s more
TRIES = 6           # for one frame, inside the stage 2's 1.5 s


class Restart(Exception):
    """The board is no longer where we thought: from the start again."""


def crc32(b):
    return zlib.crc32(b) & 0xFFFFFFFF


def image_of(path):
    """(jump table, image from IMAGE_START) of an ELF32 LE, gaps as zeros."""
    with open(path, "rb") as f:
        d = f.read()
    if len(d) < 52 or d[:4] != b"\x7fELF" or d[4] != 1 or d[5] != 1:
        raise SystemExit(f"{path}: not a 32-bit little-endian ELF")
    phoff, = struct.unpack_from("<I", d, 0x1C)
    phentsize, phnum = struct.unpack_from("<HH", d, 0x2A)
    jt, image, starts = bytearray(JT_SIZE), bytearray(), False
    # A cut file would else give a shorter image whose CRC fits.
    cut = SystemExit(f"{path}: the file is cut short: build it again")
    if phoff + phnum * phentsize > len(d):
        raise cut
    for i in range(phnum):
        p_type, p_offset, a, _p_paddr, n = struct.unpack_from("<IIIII", d, phoff + i * phentsize)
        if p_type != 1 or n == 0:
            continue
        b = d[p_offset:p_offset + n]
        if len(b) != n:
            raise cut
        if JT_START <= a and a + n <= JT_START + JT_SIZE:
            jt[a - JT_START:a - JT_START + n] = b
        elif IMAGE_START <= a and a + n <= WINDOW:
            at = a - IMAGE_START
            image.extend(bytes(max(0, at + n - len(image))))
            image[at:at + n] = b
            starts = starts or at == 0
        else:
            raise SystemExit(f"segment {a:08x}+{n} is outside {IMAGE_START:08x}..{WINDOW:08x}: "
                             "the stage 2 would refuse it")
    if not starts:
        raise SystemExit(f"no segment starts at {IMAGE_START:08x}: not a PHY62xx RAM image")
    image.extend(bytes(-len(image) % 4))
    return bytes(jt), bytes(image)


def frame(op, addr, data):
    b = struct.pack("<III", op, addr, len(data)) + data
    return b + struct.pack("<I", crc32(b))


def frames(jt, image):
    """[(what, frame)]: the image's, then the start."""
    out = []
    for start, b in ((JT_START, jt), (IMAGE_START, image)):
        for i in range(0, len(b), DATA_MAX):
            out.append((f"{start + i:08x}", frame(OP_STORE, start + i, b[i:i + DATA_MAX])))
    out.append(("start", frame(OP_GO, len(image), struct.pack("<I", crc32(jt + image)))))
    return out


def stage2_of(path):
    with open(path, "rb") as f:
        s2 = f.read()
    s2 += bytes(-len(s2) % 4)
    if len(s2) > WINDOW_SIZE:
        raise SystemExit(f"stage 2 larger than the {WINDOW_SIZE}-byte window")
    # An older one has another protocol, and waits for ever: only RST ends it.
    if READY.encode() not in s2:
        raise SystemExit(f"{path}: not this ramload.py's stage 2. Take the .bin of the same build")
    return s2


class Loader:
    """port: read(n), which waits a little, and write(b), as pyserial's."""

    def __init__(self, port, clock=time.monotonic, say=print):
        self.port, self.clock, self.say = port, clock, say
        self.buf = b""
        self.why = ""       # why the last try did not end in a loaded image

    def line(self, until):
        """The next line that is not empty, or None at that time."""
        while True:
            while b"\n" in self.buf:
                raw, self.buf = self.buf.split(b"\n", 1)
                text = raw.decode(errors="replace").strip()
                if text:
                    return text
            if self.clock() >= until:
                return None
            self.buf += self.port.read(max(1, getattr(self.port, "in_waiting", 1)))

    def wait(self, want, secs):
        """The first line that starts with one of `want`, or None."""
        until = self.clock() + secs
        while True:
            text = self.line(until)
            if text is None or text.startswith(want):
                return text
            self.say("   ", text[:100])

    def forget(self):
        """What came before the next question is no answer to it."""
        while getattr(self.port, "in_waiting", 0):
            self.port.read(self.port.in_waiting)
        self.buf = b""

    def ask(self, line, want, secs):
        self.forget()
        self.port.write(line.encode() + b"\r")
        return self.wait(want, secs)

    def enter(self, until):
        """Until a console is quiet. q for an image with the loader; R for a
        bench image without, which a reset ends. What this is to a stage 2 is
        noise, and it leaves by itself."""
        n = closing = 0
        while self.clock() < until:
            n += 1
            # \r first: the console may hold half a line.
            got = self.ask("\rR" if n % 3 == 0 else "\rq", ("quiet", "s2 reset"), ASK_S)
            if got is None:
                continue
            self.say("   ", got)
            if "channels closed" in got:
                return
            if got.startswith("quiet") and closing < 20:
                closing += 1
                n = 0       # not to be reset meanwhile
                self.wait(("quiet",), 0.3)
        if self.why:
            raise SystemExit(f"gave up. The last try that a console answered: {self.why}")
        raise SystemExit(
            "no console answered q. If the board runs an image without a console, or was "
            "switched off with O, unplug it and plug it in again; if the image in flash has "
            "no loader, flash one that does (README.md)")

    def start_stage2(self, s2):
        l_line = "L %x %x" % (len(s2), sum(s2))
        for _ in range(3):
            got = self.ask(l_line, ("ready", "L/J", "bad"), ASK_S)
            if got is not None and got.startswith("ready"):
                self.port.write(s2)
                got = self.wait(("ok", "bad"), ASK_S)
                if got is not None and got.startswith("ok"):
                    break
            self.say("    stage 2 not taken:", got)
            if got == "bad -2":     # PHY62XX_LOADER_EDEEP: the same every time
                raise SystemExit(
                    "the image on the board uses too much stack to take the stage 2 (bad -2): "
                    "its frames reach into the loader window. Reset the board and try "
                    "again; if the image in flash says the same, flash one with more stack to spare")
        else:
            raise Restart("the stage 2 was not taken")
        got = self.ask("J", ("s2 ready", "bad"), ASK_S)
        if got != READY:
            raise Restart(f"the stage 2 did not start: {got}")

    def send(self, what, f, answer):
        silent = 0
        for _ in range(TRIES):
            self.forget()
            self.port.write(f)
            got = self.wait(("ok", "go", "bad", "s2 reset"), REPLY_S)
            if got == answer:
                return
            self.say(f"    {what}: {got or 'no answer'}")
            silent += got is None
            if silent == 2 or got == "s2 reset" or answer == "go":
                break       # a refused start: something in RAM is not right
        raise Restart(f"{what} was not taken")

    def load(self, s2, todo, patience):
        until = self.clock() + patience
        while True:
            try:
                self.enter(until)
                t0 = self.clock()
                self.start_stage2(s2)
                for what, f in todo[:-1]:
                    self.send(what, f, "ok")
                self.send(*todo[-1], "go")
                self.say(f"loaded in {self.clock() - t0:.1f} s")
                return
            except Restart as e:
                self.why = str(e)
                self.say(f"{e}: again from the start")


def watch(loader, secs, cmds):
    t0 = time.monotonic()
    while (t := time.monotonic() - t0) < secs:
        got = loader.line(time.monotonic() + 0.1)
        if got is not None:
            print(f"{t:6.2f} {got}")
        if cmds and t > 1.0:
            c = cmds.pop(0)
            print(">>", c)
            loader.port.write((c + "\r").encode())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port", nargs="?")
    ap.add_argument("elf")
    ap.add_argument("--stage2", required=True, help="phy62xx_stage2.bin of the same build")
    ap.add_argument("--patience", type=float, default=90.0,
                    help="seconds to keep trying, from any state (90)")
    ap.add_argument("--watch", type=float, default=5.0)
    ap.add_argument("--cmd", action="append", default=[], help="console lines after the start")
    ap.add_argument("--dry", action="store_true")
    a = ap.parse_args()

    s2 = stage2_of(a.stage2)
    todo = frames(*image_of(a.elf))
    if a.dry or a.port is None:
        print("q")
        print("L %x %x" % (len(s2), sum(s2)), f"(+{len(s2)} bytes)")
        print("J")
        for what, f in todo:
            print(f"{what:8s} {len(f):4d} B crc {f[-4:][::-1].hex()}")
        return

    import serial
    loader = Loader(serial.Serial(a.port, 115200, timeout=0.05))
    loader.load(s2, todo, a.patience)
    watch(loader, a.watch, list(a.cmd))


if __name__ == "__main__":
    sys.exit(main())
