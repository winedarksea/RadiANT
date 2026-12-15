# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""Phase 0B several-pairs run: a second gear changer on an ANT serial device.

Opens one master channel (device type 0x74, ANT+ network key as the spike
uses) on a RadiANT dongle or any ANT device, and counts the acknowledged
commands a lever sends it. The lever (a second spike remote, `act auto`)
times its own press-to-ACK; this side only proves the commands arrived.

  python act_master.py --port COM3 --baud 57600 --dev 30003 --freq 57 --seconds 90
"""
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "..", "..", "tools"))
from ant_probe import EP_OUT, FrameReader, close_device, open_device, reset_stack  # noqa: E402
from ant_wire import frame  # noqa: E402

ANT_PLUS_KEY = bytes([0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45])
NETWORK_KEY, ASSIGN, CHANNEL_ID, PERIOD, RADIO_FREQ, OPEN = 0x46, 0x42, 0x51, 0x43, 0x45, 0x4B
CLOSE, UNASSIGN, BROADCAST, ACKED, RESPONSE = 0x4C, 0x41, 0x4E, 0x4F, 0x40


def send(dev, reader, mid, payload):
    dev.write(EP_OUT, frame(mid, bytes(payload)))
    t_end = time.monotonic() + 1.0
    while time.monotonic() < t_end:
        r = reader.next_frame(t_end)
        if r is None:
            break
        rid, p = r
        if rid == RESPONSE and len(p) >= 3 and p[1] == mid:
            return p[2]
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port")
    ap.add_argument("--baud", type=int, default=57600)
    ap.add_argument("--serial")
    ap.add_argument("--dev", type=int, default=30003)
    ap.add_argument("--freq", type=int, default=57)
    ap.add_argument("--period", type=int, default=273)
    ap.add_argument("--seconds", type=float, default=90.0)
    a = ap.parse_args()
    dev = open_device(False, serial=a.serial, port=a.port, baud=a.baud)
    reader = FrameReader(dev, timeout_ms=200)
    if not reset_stack(dev, reader):
        sys.exit("no startup message after reset")
    steps = [
        (NETWORK_KEY, bytes([0]) + ANT_PLUS_KEY),
        (ASSIGN, [0, 0x10, 0]),
        (CHANNEL_ID, [0, a.dev & 0xFF, a.dev >> 8, 0x74, 5]),
        (PERIOD, [0, a.period & 0xFF, a.period >> 8]),
        (RADIO_FREQ, [0, a.freq]),
        (OPEN, [0]),
        (BROADCAST, [0, 0x10, 0, 0, 6, 0xFF, 0xFF, 0xFF, 0xFF]),
    ]
    for mid, p in steps:
        rc = send(dev, reader, mid, p)
        if rc != 0:
            sys.exit(f"0x{mid:02X} refused: {rc}")
    print(f"master #{a.dev} on RF {a.freq}, period {a.period}", flush=True)
    seen, acked, last = set(), 0, None
    t0 = time.monotonic()
    t_print = t0 + 10
    while time.monotonic() - t0 < a.seconds:
        r = reader.next_frame(time.monotonic() + 0.5)
        if r is None:
            continue
        rid, p = r
        if rid == ACKED and len(p) >= 9 and p[0] == 0:
            acked += 1
            ctr = p[2] | (p[3] << 8)
            if ctr != last:
                seen.add(ctr)
                last = ctr
        if time.monotonic() > t_print:
            print(f"  {time.monotonic() - t0:.0f} s: commands {len(seen)} (frames {acked})",
                  flush=True)
            t_print += 10
    send(dev, reader, CLOSE, [0])
    time.sleep(0.3)
    send(dev, reader, UNASSIGN, [0])
    close_device(dev)
    print(f"RESULT commands={len(seen)} frames={acked} dup={acked - len(seen)}")


if __name__ == "__main__":
    main()
