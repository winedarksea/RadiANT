# SPDX-License-Identifier: Apache-2.0
"""pair.py REAR_EXE FRONT_EXE [KEY=VALUE ...]: the two-node simulation.

R_x=v and F_x=v set PAIR_x of one node, x=v of both (src/harness.c), for
example F_START=101590 (the front's grid 1.59 ms after the rear's, which
starts at 100000), F_REBOOT=8000000, PRESS=5000000, END=30000000, LOSS=20.
GROUP=20000000 GROUP_EVERY=30000000 groups the two again by their buttons.
AWAKE=8000 sends both to standby after 8 s, OWN=<us> puts the front's slot
elsewhere, V=1 prints every frame.
"""
import os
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


if __name__ == "__main__":
    run(sys.argv[1], sys.argv[2], dict(a.split("=", 1) for a in sys.argv[3:]))
