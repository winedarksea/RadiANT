#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""On-air weigh-in bench for apps/scale (provenance milestone 2, phase 13).

    python tools/ant_scale_bench.py --serial <stick> --dev 4250 [--strict]
        [--seconds 90] [--out result.json]

Runs the reference relay (tools/ant_race_relay.py, UsbLink on a real ANT
stick) and the reference race server in one process, with no TCP between
them, against a provisioned apps/scale on the air. It requests one weigh-in,
fetches the certificate and the nonce-bound statement over 0xF6 (RESEND
included), and prints the weigh-in receipt and the transfer timing.

Trust is DEMO mode with the published demo batch
(tools/ant_provenance_fixtures.py): the bench certificate comes from
`tools/ant_provenance_provision.py issue --equipment 4 --profiles 0x04`.
The simulator signs every statement negative (vouch bit 0), so the expected
result is "authenticated but not verified" with the simulated-source label
as the only reasons. Any other reason is a finding.

Drive the scale from its shell meanwhile: `scale load=75.00`,
`scale step on`, `scale stable yes`. Without --strict the request may come
before or after the reading; with --strict the reading must become stable
after the request, so step on once the request is printed.
"""
from __future__ import annotations

import argparse
import collections
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_fixtures as fx  # noqa: E402
import ant_provenance_trust as trust  # noqa: E402
import ant_race_relay as relay  # noqa: E402
import ant_race_server as srv  # noqa: E402
from ant_provenance_weight import WeightPolicy  # noqa: E402

US = srv.US
EID = "scale-bench"
EXPECTED_REASONS = {"negative statement label", "simulated source"}


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--serial", help="USB ANT stick serial")
    ap.add_argument("--port", help="UART ANT stick port")
    ap.add_argument("--baud", type=int, default=57600)
    ap.add_argument("--dev", type=lambda s: int(s, 0), default=4250,
                    help="scale device number (default 4250)")
    ap.add_argument("--strict", action="store_true",
                    help="strict freshness: the reading must follow the request")
    ap.add_argument("--seconds", type=float, default=90.0,
                    help="give up after this long (default 90)")
    ap.add_argument("--cert", help="a kept certificate (hex): skips GET_CERT, "
                    "so the run times the statement alone")
    ap.add_argument("--out", help="write the result JSON here")
    args = ap.parse_args(argv)

    spec = relay.parse_chan("0x77:%d:5" % args.dev, 0)
    ctx = trust.TrustContext(trust.MODE_DEMO,
                             extra_batches=(fx.Fixtures().demo_batch,))
    token = os.urandom(16)
    entrant = srv.EntrantConfig(EID, token, pv.Channel(1, 0x0B, 5),
                                srv.FeedInput("scorer"),
                                scale_channel=spec.channel,
                                scale_cert=bytes.fromhex(args.cert)
                                if args.cert else None)
    outgoing, incoming = collections.deque(), collections.deque()
    server = srv.RaceServer(
        srv.RaceConfig("scale-bench", weigh_in_window_us=(0, 24 * 3600 * US)),
        [entrant], trust_ctx=ctx,
        emit=lambda _conn, line: outgoing.append(line),
        policy=srv.RacePolicy(sessions_per_entrant=0))
    # No power device on this bench: keep the entrant's own channel quiet.
    server.entrants[EID].cert_wanted = False

    link = relay.UsbLink([spec], serial=args.serial, port=args.port,
                         baud=args.baud)
    t0 = time.monotonic()

    def now_us() -> int:
        return US + int((time.monotonic() - t0) * US)

    events = []

    def note(what, **kw):
        at = (time.monotonic() - t0)
        events.append(dict(t_s=round(at, 3), what=what, **kw))
        print("%8.3f s  %s %s" % (at, what, " ".join(
            "%s=%s" % kv for kv in kw.items())), flush=True)

    first = {"page1": None, "f6": None}
    frames = []                 # (t_s, byte 1, byte 2) of every 0xF6 heard
    requests = []               # (t_s, first byte of each request frame)
    inner_send = link.send_acked

    def send_logged(ch, frame, done):
        requests.append((round(time.monotonic() - t0, 3), bytes(frame[:3]).hex()))
        inner_send(ch, frame, done)

    link.send_acked = send_logged
    rly = relay.Relay(token, link, incoming.append,
                      clock=lambda: now_us() // 1000)
    inner = link.on_broadcast

    def watch(ch, page):
        if page[0] == 1 and first["page1"] is None:
            first["page1"] = time.monotonic() - t0
            note("scale heard", weight_centi_kg=page[6] | page[7] << 8,
                 caps="0x%02X" % page[3])
        if page[0] == pv.PAGE_TRANSFER:
            if first["f6"] is None:
                first["f6"] = time.monotonic() - t0
                note("first 0xF6 frame")
            frames.append((round(time.monotonic() - t0, 3), page[1], page[2]))
        inner(ch, page)

    link.on_broadcast = watch
    link.setup()
    rly.hello_server()
    policy = WeightPolicy(strict_after_request=args.strict)
    requested = None
    receipt = None
    try:
        while time.monotonic() - t0 < args.seconds:
            link.pump(0.02)
            now = now_us()
            while incoming:
                server.handle_line("relay", incoming.popleft(), now)
            if requested is None and first["page1"] is not None:
                nonce = server.request_weigh_in(EID, now, policy=policy)
                requested = time.monotonic() - t0
                note("weigh-in requested", nonce=nonce.hex(),
                     strict=args.strict)
            server.poll(now)
            sc = server.scales[EID]
            if sc.cert is not None and first.get("cert") is None:
                first["cert"] = time.monotonic() - t0
                note("certificate held", fetched=args.cert is None)
            while outgoing:
                rly.handle_server_line(outgoing.popleft())
            receipt = server.weigh_in_receipt(EID)
            if receipt is not None:
                note("receipt", verdict=receipt["verdict"])
                break
    finally:
        link.close()

    scale = server.scales[EID]
    result = {
        "receipt": receipt,
        "pass": bool(receipt and receipt["authenticated"] and
                     set(receipt["reasons"]) <= EXPECTED_REASONS),
        "timing_s": {"first_page1": first["page1"], "requested": requested,
                     "cert_held": first.get("cert"),
                     "first_f6": first["f6"],
                     "receipt": events[-1]["t_s"] if receipt else None},
        "server_stats": dict(scale.stats),
        "relay_stats": vars(rly.stats) if hasattr(rly.stats, "__dict__")
        else str(rly.stats),
        "events": events,
        "f6_frames": frames,
        "requests": requests,
    }
    text = json.dumps(result, indent=2, sort_keys=True, default=str)
    print(text)
    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            f.write(text + "\n")
    if receipt is None:
        print("FAIL: no receipt within %.0f s" % args.seconds)
        return 2
    print("PASS" if result["pass"] else
          "FAIL: unexpected reasons %s" % sorted(set(receipt["reasons"])
                                                 - EXPECTED_REASONS))
    return 0 if result["pass"] else 1


if __name__ == "__main__":
    sys.exit(main())
