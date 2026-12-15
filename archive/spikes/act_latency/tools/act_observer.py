# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""An observer (a head unit) of the gear changer, on any ANT device.

One slave channel at the observer period of docs/radiant-shifting.md section
5.1 (8190 counts, every 30th slot of the 120 Hz grid). Prints each loss and
each re-acquisition with its time, then totals: what a display sees while the
gear changer goes to standby and wakes.

  python act_observer.py --dev 30001 --seconds 120
"""
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(__file__))
from act_master import (  # noqa: E402
    ANT_PLUS_KEY, ASSIGN, BROADCAST, CHANNEL_ID, CLOSE, NETWORK_KEY, OPEN, PERIOD,
    RADIO_FREQ, RESPONSE, FrameReader, close_device, open_device, reset_stack, send)

SEARCH_TIMEOUT = 0x44
EV_RX_FAIL, EV_GO_TO_SEARCH = 0x02, 0x08


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port")
    ap.add_argument("--baud", type=int, default=57600)
    ap.add_argument("--serial")
    ap.add_argument("--dev", type=int, default=30001)
    ap.add_argument("--freq", type=int, default=57)
    ap.add_argument("--period", type=int, default=8190)
    ap.add_argument("--seconds", type=float, default=60.0)
    a = ap.parse_args()
    dev = open_device(False, serial=a.serial, port=a.port, baud=a.baud)
    reader = FrameReader(dev, timeout_ms=200)
    if not reset_stack(dev, reader):
        sys.exit("no startup message after reset")
    for mid, p in [
        (NETWORK_KEY, bytes([0]) + ANT_PLUS_KEY),
        (ASSIGN, [0, 0x00, 0]),
        (CHANNEL_ID, [0, a.dev & 0xFF, a.dev >> 8, 0x74, 0]),
        (PERIOD, [0, a.period & 0xFF, a.period >> 8]),
        (RADIO_FREQ, [0, a.freq]),
        (SEARCH_TIMEOUT, [0, 255]),
        (OPEN, [0]),
    ]:
        rc = send(dev, reader, mid, p)
        if rc != 0:
            sys.exit(f"0x{mid:02X} refused: {rc}")
    t0 = time.monotonic()
    heard = fails = losses = 0
    last = None
    lost_at = t0
    while time.monotonic() - t0 < a.seconds:
        r = reader.next_frame(time.monotonic() + 0.5)
        if r is None:
            continue
        mid, p = r
        now = time.monotonic()
        if mid == BROADCAST and p[0] == 0:
            heard += 1
            if lost_at is not None:
                print(f"{now - t0:8.2f} s  acquired after {now - lost_at:.2f} s", flush=True)
                lost_at = None
            last = now
        elif mid == RESPONSE and len(p) >= 3 and p[0] == 0 and p[1] == 1:
            if p[2] == EV_RX_FAIL:
                fails += 1
            elif p[2] == EV_GO_TO_SEARCH:
                losses += 1
                # What the rider sees: from the last message, not the event.
                lost_at = last if last is not None else now
                print(f"{now - t0:8.2f} s  lost", flush=True)
    print(f"OBSERVER heard={heard} rx_fail={fails} losses={losses} "
          f"seconds={a.seconds:.0f} expected={a.seconds * 32768 / a.period:.0f}")
    send(dev, reader, CLOSE, [0])
    close_device(dev)


if __name__ == "__main__":
    main()
