# SPDX-License-Identifier: Apache-2.0
"""pair.py REAR_EXE FRONT_EXE [LEVER_EXE] [KEY=VALUE ...]: the simulation.

R_x=v, F_x=v and L_x=v set PAIR_x of one node, x=v of all (src/harness.c), for
example F_START=101590 (the front's grid 1.59 ms after the rear's, which
starts at 100000), F_REBOOT=8000000, PRESS=5000000, END=30000000, LOSS=20.
GROUP=20000000 GROUP_EVERY=30000000 groups the two again by their buttons.
SPOIL=1 with it: the rear hears no answer to Set Role; SPOIL=2: and the front's
new slot goes then. TAKEOVER=20000000: another rear groups with the front.
FILL=4: so many levers in the front's table too. STOP=2 or 3 with FILL=6: the
rider stops the grouping when the old slot has lent its place, before or after the
new one's Set Role; STOP2=1 with it: and the clean-up too.
R_RESET=<us> or F_RESET=<us> removes every pairing there, as its button held for
15 s; with R_REBOOT or F_REBOOT a little later the power goes in the middle, and
with F_BUSY=<ms> its first and last write take that long, as on real flash.
R_AWAY=<us>: an old slot is left at a front that is off, and the rear searches for it;
with GROUP=<a second later> the rider groups again while it still does.
L_FORGET=<us>: the lever forgets the rear, and says how that went.
AWAKE=8000 sends both to standby after 8 s, OWN=<us> puts the front's slot
elsewhere, V=1 prints every frame.

The front's EXE as the third node with L_OLD=1 is a front that was grouped before
the other one and still follows the rear.

With LEVER_EXE the presses come from a real lever, the third node: L_PRESS and
L_PRESS_EVERY. PRESS presses the rear's own lever, which needs no radio, and
PRESS2=<us> presses it again so long after each press. "press" and "got" lines
give the command's counter at the rear and at the front.
R_KEEP=1: of two frames at once the rear hears the front's, =2 the lever's.

Presses at fixed times meet the same few phases of Bluetooth (R_BLE_EVERY) and of
the rear's own beacons in every run, whatever the SEED: a P95 is then one phase. To
compare two builds, give each run its own PRESS and PRESS_EVERY. And count a press as
lost by "got", not by "shift": the press after a lost one asks for the gear that is
in, so no shift follows it either.

LATE=<ms> checks that no forwarded shift begins to run at the front more than
that after the rear took its press, prints the longest time and exits 1 when
one did, or when no shift was found at all.
LOST=1 checks that the front had the command of every press of the rear's own lever
("got") within a second, prints those it had not, and exits 1 when there is one, or
when no press was found at all. A press out of standby whose first beacon comes just
behind the rear's own 0x22 frame (rear.conf;relay.conf and front.conf;relay.conf,
until 2026-12-26 lost):
  SEED=1015 F_START=654438 END=50000000 PRESS=6911167 PRESS_EVERY=2056122 AWAKE=2000 LOST=1
"""
import os
import re
import subprocess
import sys
import tempfile


def run(exes, opts, out=None):
    nodes = list(zip("RFL", "msl", exes, (100000, 101590, 100000)))
    ids = range(len(nodes))
    pipe = {(a, b): os.pipe() for a in ids for b in ids if a != b}  # from a to b
    ps = []
    with tempfile.TemporaryDirectory() as d:
        for i, (role, name, exe, start) in enumerate(nodes):
            rd = [pipe[k, i][0] for k in ids if k != i]
            wr = [pipe[i, k][1] for k in ids if k != i]
            flash = os.path.join(d, role)
            env = dict(os.environ, PAIR_ROLE=name, PAIR_RD=",".join(map(str, rd)),
                       PAIR_WR=",".join(map(str, wr)), PAIR_LEVER=str(int(len(nodes) > 2)),
                       PAIR_START=str(start), PAIR_FLASH=flash)
            for k, v in opts.items():
                if k[:2] in ("R_", "F_", "L_"):
                    if k[0] == role:
                        env["PAIR_" + k[2:]] = v
                else:
                    env["PAIR_" + k] = v
            seed = opts.get("SEED", "1")
            ps.append(subprocess.Popen(
                [exe, "-flash=" + flash, "-seed=%d" % (int(seed) * 2 + (role == "R") + 1000003 * (role == "L"))],
                env=env, pass_fds=rd + wr, stdout=out, stderr=subprocess.STDOUT))
        for f in sum(pipe.values(), ()):
            os.close(f)
        for p in ps:
            p.wait()


def late(text, limit_ms):
    """The ms from the press to the shift, for each shift; the late ones. The
    presses are further apart than a press lives, so the last one is its own."""
    ev = sorted((int(t), what) for t, what in re.findall(r"^[RFL] (\d+) us (press|shift)", text, re.M))
    took, press = [], None
    for t, what in ev:
        if what == "press":
            press = t
        elif press is not None:
            took.append((t - press) / 1000.0)
    return took, [t for t in took if t > limit_ms]


def lost(text, end_us):
    """The presses, and the times of those whose command the front did not have
    within a second or before the next one."""
    got = {(int(c), int(t)) for t, c in re.findall(r"^F (\d+) us got (\d+)", text, re.M)}
    ps = [(int(t), int(c)) for t, c in re.findall(r"^R (\d+) us press (\d+)", text, re.M)]
    ends = [t for t, _ in ps[1:]] + [end_us]
    ps = [(t, c, min(e, t + 1000000)) for (t, c), e in zip(ps, ends) if t < end_us - 1500000]
    return ps, [t for t, c, e in ps if not any(g == c and t <= at < e for g, at in got)]


if __name__ == "__main__":
    exes = [a for a in sys.argv[1:] if "=" not in a]
    opts = dict(a.split("=", 1) for a in sys.argv[1:] if "=" in a)
    if "LATE" not in opts and "LOST" not in opts:
        run(exes, opts)
        sys.exit(0)
    limit = float(opts.pop("LATE", 0))
    check_lost = opts.pop("LOST", "0") != "0"
    with tempfile.TemporaryFile("w+", errors="replace") as f:
        run(exes, opts, f)
        f.seek(0)
        text = f.read()
    sys.stdout.write(text)
    if check_lost:
        ps, gone = lost(text, int(opts.get("END", 10000000)))
        print("LOST %d of %d presses, at %s us" % (len(gone), len(ps), gone))
        if limit == 0:
            sys.exit(1 if gone or not ps else 0)
    # nothing found is no pass: a node that never started prints nothing either
    took, bad = late(text, limit)
    print("LATE shifts %d max %.0f ms, over %.0f ms: %d" % (len(took), max(took or [0]), limit, len(bad)))
    sys.exit(1 if bad or not took or (check_lost and (gone or not ps)) else 0)
