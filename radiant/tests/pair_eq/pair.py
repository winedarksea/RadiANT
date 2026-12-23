# SPDX-License-Identifier: Apache-2.0
"""pair.py REAR_EXE FRONT_EXE [KEY=VALUE ...]: the two-node simulation.

R_x=v and F_x=v set PAIR_x of one node, x=v of both (src/harness.c), for
example F_START=101590 (the front's grid 1.59 ms after the rear's, which
starts at 100000), F_REBOOT=8000000, PRESS=5000000, END=30000000, LOSS=20.
GROUP=20000000 GROUP_EVERY=30000000 groups the two again by their buttons.
AWAKE=8000 sends both to standby after 8 s, OWN=<us> puts the front's slot
elsewhere, V=1 prints every frame.

LATE=<ms> checks that no forwarded shift begins to run at the front more than
that after the rear took its press, prints the longest time and exits 1 when
one did.
"""
import os
import re
import subprocess
import sys
import tempfile


def run(rear, front, opts, out=None):
    r1, w1 = os.pipe()
    r2, w2 = os.pipe()
    ps = []
    with tempfile.TemporaryDirectory() as d:
        for role, exe, rd, wr, start in (("R", rear, r1, w2, 100000), ("F", front, r2, w1, 101590)):
            flash = os.path.join(d, role)
            env = dict(os.environ, PAIR_ROLE="m" if role == "R" else "s", PAIR_RD=str(rd),
                       PAIR_WR=str(wr), PAIR_START=str(start), PAIR_FLASH=flash)
            for k, v in opts.items():
                if k[:2] in ("R_", "F_"):
                    if k[0] == role:
                        env["PAIR_" + k[2:]] = v
                else:
                    env["PAIR_" + k] = v
            seed = opts.get("SEED", "1")
            ps.append(subprocess.Popen(
                [exe, "-flash=" + flash, "-seed=%d" % (int(seed) * 2 + (role == "R"))],
                env=env, pass_fds=(rd, wr), stdout=out, stderr=subprocess.STDOUT))
        for f in (r1, w1, r2, w2):
            os.close(f)
        for p in ps:
            p.wait()


def late(text, limit_ms):
    """The ms from the press to the shift, for each shift; the late ones. The
    presses are further apart than a press lives, so the last one is its own."""
    ev = sorted((int(t), what) for t, what in re.findall(r"^[RF] (\d+) us (press|shift)", text, re.M))
    took, press = [], None
    for t, what in ev:
        if what == "press":
            press = t
        elif press is not None:
            took.append((t - press) / 1000.0)
    return took, [t for t in took if t > limit_ms]


if __name__ == "__main__":
    opts = dict(a.split("=", 1) for a in sys.argv[3:])
    if "LATE" not in opts:
        run(sys.argv[1], sys.argv[2], opts)
        sys.exit(0)
    limit = float(opts.pop("LATE"))
    with tempfile.TemporaryFile("w+", errors="replace") as f:
        run(sys.argv[1], sys.argv[2], opts, f)
        f.seek(0)
        text = f.read()
    took, bad = late(text, limit)
    sys.stdout.write(text)
    print("LATE shifts %d max %.0f ms, over %.0f ms: %d" % (len(took), max(took or [0]), limit, len(bad)))
    sys.exit(1 if bad else 0)
