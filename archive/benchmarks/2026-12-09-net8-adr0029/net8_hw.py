"""net8 hardware checks (ADR 0029). Run with the NCS python; imports tools/ from this repo.

status <dev>             : channel status byte for a slave assigned on nets 0..7
link <mdev> <sdev> <net> <keyhex|antplus> [seconds]
                         : master on mdev, wildcard slave on sdev, same key;
                           counts broadcasts the slave hears.
dev = usb:<serial suffix> | port:COMx
"""
import sys, time
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from ant_probe import EP_OUT, FrameReader, frame, open_device, reset_stack, expect  # noqa
from ant_scan import ANT_PLUS_KEY, command  # noqa

RF = 66          # off the ANT+ 57, off Zwift's
PERIOD = 8192    # 4 Hz
DEVNUM = 0x2929


def opendev(spec):
    kind, val = spec.split(":", 1)
    if kind == "usb":
        d = open_device(False, serial=val)
    else:
        d = open_device(False, port=val, baud=57600)
    r = FrameReader(d)
    if not reset_stack(d, r):
        sys.exit(f"{spec}: no startup after reset")
    return d, r


def status(spec):
    d, r = opendev(spec)
    for net in range(8):
        if not command(d, r, 0x42, bytes([0, 0x00, net]), f"assign net {net}"):
            print(f"net {net}: assign refused")
            continue
        d.write(EP_OUT, frame(0x4D, bytes([0, 0x52])))
        p = expect(r, 0x52, 2.0)
        if p is None:
            print(f"net {net}: no status reply")
        else:
            b = p[1]
            print(f"net {net}: status 0x{b:02X}  state={b & 3} "
                  f"net bits={(b >> 2) & 3:02b} type=0x{b >> 4:X}")
        command(d, r, 0x41, bytes([0]), "unassign")


def setup(d, r, net, key, master):
    ok = command(d, r, 0x46, bytes([net]) + key, f"key net {net}")
    ok = ok and command(d, r, 0x42, bytes([0, 0x10 if master else 0x00, net]), "assign")
    did = DEVNUM if master else 0
    ok = ok and command(d, r, 0x51, bytes([0, did & 0xFF, did >> 8,
                                           0x78 if master else 0, 1 if master else 0]), "id")
    ok = ok and command(d, r, 0x43, bytes([0, PERIOD & 0xFF, PERIOD >> 8]), "period")
    ok = ok and command(d, r, 0x45, bytes([0, RF]), "rf")
    if master:
        d.write(EP_OUT, frame(0x4E, bytes([0, 1, 2, 3, 4, 5, 6, 7, 8])))
    ok = ok and command(d, r, 0x4B, bytes([0]), "open")
    return ok


def drain(r, until):
    n = 0
    while True:
        res = r.next_frame(until)
        if res is None:
            return n
        n += 1


def link(mspec, sspec, net, keyarg, seconds):
    skeyarg = keyarg
    if "/" in keyarg:
        keyarg, skeyarg = keyarg.split("/")
    key = ANT_PLUS_KEY if keyarg == "antplus" else bytes.fromhex(keyarg)
    skey = ANT_PLUS_KEY if skeyarg == "antplus" else bytes.fromhex(skeyarg)
    md, mr = opendev(mspec)
    sd, sr = opendev(sspec)
    if not setup(md, mr, net, key, True):
        sys.exit("master setup failed")
    if not setup(sd, sr, net, skey, False):
        sys.exit("slave setup failed")
    t_open = time.monotonic()
    first = None
    bcast = 0
    events = {}
    end = t_open + seconds
    while time.monotonic() < end:
        drain(mr, time.monotonic() + 0.01)
        res = sr.next_frame(time.monotonic() + 0.05)
        if res is None:
            continue
        mid, p = res
        if mid in (0x4E, 0x4F, 0x50) and p and p[0] == 0:
            bcast += 1
            if first is None:
                first = time.monotonic() - t_open
        elif mid == 0x40 and len(p) >= 3 and p[1] == 1:
            events[p[2]] = events.get(p[2], 0) + 1
    exp = seconds * 32768 / PERIOD
    print(f"RESULT net={net} key={keyarg[:6]}/{skeyarg[:6]} "
          f"{mspec}->{sspec}: {bcast} broadcasts in {seconds}s (~{exp:.0f} sent), "
          f"first at {first if first is None else round(first, 2)} s, "
          f"slave events {{{', '.join(f'0x{k:02X}:{v}' for k, v in sorted(events.items()))}}}")
    for d, r in ((md, mr), (sd, sr)):
        reset_stack(d, r)


if __name__ == "__main__":
    a = sys.argv[1:]
    if a[0] == "status":
        status(a[1])
    else:
        link(a[1], a[2], int(a[3]), a[4], float(a[5]) if len(a) > 5 else 15.0)
