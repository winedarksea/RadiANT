# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room. Send shell lines to a CDC ACM console, print the reply.
#   python sh.py COM14 "act status" ["act stats" ...] [--wait S]
import sys, time, serial

def run(port, cmds, wait=1.0):
    s = serial.Serial(port, 115200, timeout=0.1)
    s.dtr = True
    time.sleep(0.2)
    s.reset_input_buffer()
    out = []
    for c in cmds:
        s.write((c + "\r\n").encode())
        t_end = time.time() + wait
        buf = b""
        while time.time() < t_end:
            b = s.read(4096)
            if b:
                buf += b
                t_end = max(t_end, time.time() + 0.3)
        out.append(buf.decode(errors="replace"))
    s.close()
    return out

if __name__ == "__main__":
    args = sys.argv[1:]
    wait = 1.0
    if "--wait" in args:
        i = args.index("--wait"); wait = float(args[i + 1]); del args[i:i + 2]
    for r in run(args[0], args[1:], wait):
        print(r)
