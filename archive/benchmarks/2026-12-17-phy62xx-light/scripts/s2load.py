# RAM-load a full-size PHY62xx image through v3z's `L` (flash must hold v3z or later):
# reset to flash, L + J the stage-2 loader, then send the image's segments and run it.
# Nothing is written to flash.
#   s2load.py COM18 <image.elf> [secs to watch] [cmd ...]
import sys, time, struct, subprocess, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pbx import Pb, G
port, elf = sys.argv[1], sys.argv[2]
watch = float(sys.argv[3]) if len(sys.argv) > 3 else 5.0
cmds = sys.argv[4:]
S2 = os.path.join(os.path.dirname(os.path.abspath(__file__)), "stage2.bin")

def seg(sections):
    out = elf + ".seg.bin"
    subprocess.check_call([G, "-O", "binary"] + sum((["-j", s] for s in sections), []) + [elf, out])
    d = open(out, "rb").read(); os.remove(out); return d

pb = Pb(port)
print(pb.cmd("R", 2.0, None))                       # back to flash v3z
d = open(S2, "rb").read(); d += b"\0" * (-len(d) % 4)
r = pb.cmd("L %x %x" % (len(d), sum(d)), 1.0, "ready"); print(r)
if "ready" not in r: raise SystemExit("no ready from v3z")
pb.s.write(d); time.sleep(len(d) / 11520 * 1.2 + 0.2)
print(pb.cmd("", 1.0)); r = pb.cmd("J", 1.5, "s2 ready"); print(r)
if "s2 ready" not in r: raise SystemExit("no stage 2")
t0 = time.time()
for addr, sections in ((0x1fff0000, [".jt"]), (0x1fff1838, [".text", ".data"])):
    b = seg(sections); b += b"\0" * (-len(b) % 4)
    pb.take(); pb.s.write(b"S" + struct.pack("<II", addr, len(b)))
    for i in range(0, len(b), 512): pb.s.write(b[i:i + 512]); time.sleep(512 / 11520 * 1.05)
    pb.s.write(struct.pack("<I", sum(b) & 0xffffffff))
    e = time.time() + 3; got = []
    while time.time() < e and not any(l.startswith(("ok", "bad", "timeout")) for _, l in got):
        time.sleep(0.02); got += pb.take()
    print("%08x %6d B:" % (addr, len(b)), [l for _, l in got])
    if not any(l.startswith("ok") for _, l in got): raise SystemExit("segment failed")
print("loaded in %.1f s" % (time.time() - t0))
pb.s.write(b"G"); e = time.time() + watch; t1 = time.time()
while time.time() < e:
    time.sleep(0.05)
    for t, l in pb.take(): print("%6.3f %s" % (t - t1, l))
    if cmds and time.time() - t1 > 1.5:
        c = cmds.pop(0); print(">>", c); pb.s.write((c + "\r").encode())
pb.stop = True
