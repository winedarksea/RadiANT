#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room. The owner's PB-03F bench loader
# (archive/benchmarks/2026-12-17-phy62xx-light/scripts/s2load.py), for the
# light's own console loader (loader/README.md).
"""Load a PHY62xx image into RAM through the light's console and run it.

Nothing is written to flash: a reset brings back the image in flash.

  python ramload.py COM18 build/pb_spec/spectrum_tx.elf \
      --stage2 build/pb_ldr/phy62xx_stage2.bin [--watch 5] [--cmd "T 57 3 0"]
  python ramload.py --dry build/pb_spec/spectrum_tx.elf --stage2 ...

Steps: `q` (the light goes quiet and closes its channels), `L <len> <sum>`
and the stage 2's bytes into the loader window, `J` to start it, then each
loadable segment of the ELF as 'S' addr len bytes sum, then 'G'. --dry
prints what would be sent and touches no port.
"""
import argparse
import struct
import sys
import time

IMAGE_START = 0x1FFF1838
RAM_LOW = 0x1FFF0000
WINDOW = 0x1FFFFA00         # loader/phy62xx_loader.ld


def segments(path):
    """(address, bytes) for every PT_LOAD with file contents, ELF32 LE."""
    d = open(path, "rb").read()
    if d[:4] != b"\x7fELF" or d[4] != 1 or d[5] != 1:
        raise SystemExit(f"{path}: not a 32-bit little-endian ELF")
    phoff, = struct.unpack_from("<I", d, 0x1C)
    phentsize, phnum = struct.unpack_from("<HH", d, 0x2A)
    out = []
    for i in range(phnum):
        p_type, p_offset, p_vaddr, _p_paddr, p_filesz = struct.unpack_from(
            "<IIIII", d, phoff + i * phentsize)
        if p_type == 1 and p_filesz > 0:
            b = d[p_offset:p_offset + p_filesz]
            b += b"\0" * (-len(b) % 4)
            out.append((p_vaddr, b))
    out.sort()
    for a, b in out:
        if a < RAM_LOW or a + len(b) > WINDOW:
            raise SystemExit(f"segment {a:08x}+{len(b)} is outside {RAM_LOW:08x}..{WINDOW:08x}: "
                             "the stage 2 would refuse it")
    if not any(a == IMAGE_START for a, _ in out):
        raise SystemExit(f"no segment starts at {IMAGE_START:08x}: not a PHY62xx RAM image")
    return out


class Port:
    def __init__(self, name):
        import serial
        self.s = serial.Serial(name, 115200, timeout=0.05)
        self.buf = b""

    def lines_until(self, want, secs):
        """Every line seen until one starts with any of `want` (a tuple)."""
        got, t_end = [], time.time() + secs
        while time.time() < t_end:
            self.buf += self.s.read(4096)
            while b"\n" in self.buf:
                line, self.buf = self.buf.split(b"\n", 1)
                text = line.decode(errors="replace").strip()
                if text:
                    got.append(text)
                    if text.startswith(want):
                        return got
        return got

    def cmd(self, line, want, secs):
        self.s.write((line + "\r").encode())
        return self.lines_until(want, secs)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port", nargs="?")
    ap.add_argument("elf")
    ap.add_argument("--stage2", required=True, help="phy62xx_stage2.bin from the light's build")
    ap.add_argument("--watch", type=float, default=5.0)
    ap.add_argument("--cmd", action="append", default=[], help="console lines after the start")
    ap.add_argument("--dry", action="store_true")
    a = ap.parse_args()

    s2 = open(a.stage2, "rb").read()
    s2 += b"\0" * (-len(s2) % 4)
    if len(s2) > 512:
        raise SystemExit("stage 2 larger than the 512-byte window")
    segs = segments(a.elf)
    l_line = "L %x %x" % (len(s2), sum(s2))
    if a.dry or a.port is None:
        print("q")
        print(l_line, f"(+{len(s2)} bytes)")
        print("J")
        for addr, b in segs:
            print(f"S {addr:08x} {len(b):6d} B sum {sum(b) & 0xFFFFFFFF:08x}")
        print("G")
        return

    p = Port(a.port)
    for _ in range(10):
        got = p.cmd("q", ("quiet",), 1.0)
        print(got)
        if any("channels closed" in g for g in got):
            break
        time.sleep(0.3)
    else:
        raise SystemExit("the light did not close its channels")
    got = p.cmd(l_line, ("ready", "L/J", "bad"), 1.5)
    print(got)
    if not any(g.startswith("ready") for g in got):
        raise SystemExit("no ready")
    p.s.write(s2)
    got = p.lines_until(("ok", "bad"), 2.0)
    print(got)
    if not any(g.startswith("ok") for g in got):
        raise SystemExit("stage 2 not taken")
    got = p.cmd("J", ("s2 ready", "bad"), 2.0)
    print(got)
    if not any(g.startswith("s2 ready") for g in got):
        raise SystemExit("stage 2 did not start")
    t0 = time.time()
    for addr, b in segs:
        p.s.write(b"S" + struct.pack("<II", addr, len(b)))
        for i in range(0, len(b), 512):
            p.s.write(b[i:i + 512])
            time.sleep(512 / 11520 * 1.05)
        p.s.write(struct.pack("<I", sum(b) & 0xFFFFFFFF))
        got = p.lines_until(("ok", "bad", "timeout"), 3.0)
        print(f"{addr:08x} {len(b):6d} B:", got)
        if not any(g.startswith("ok") for g in got):
            raise SystemExit("segment refused")
    print(f"loaded in {time.time() - t0:.1f} s")
    p.s.write(b"G")
    t1 = time.time()
    cmds = list(a.cmd)
    while time.time() - t1 < a.watch:
        for g in p.lines_until((), 0.1):
            print(f"{time.time() - t1:6.2f} {g}")
        if cmds and time.time() - t1 > 1.0:
            c = cmds.pop(0)
            print(">>", c)
            p.s.write((c + "\r").encode())


if __name__ == "__main__":
    sys.exit(main())
