#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run the reference race server against the experimental BLE smart trainer."""
from __future__ import annotations

import argparse
import asyncio
import json
import secrets
import time
from collections import deque
from itertools import pairwise
from pathlib import Path

import ant_provenance as pv
import ant_provenance_ble as ble
import ant_provenance_fixtures as fixtures
import ant_provenance_trust as trust
import ant_race_server as race


class Link:
    """GATT framing and the existing server relay records."""

    def __init__(self, client, channel, token, context, *, now=time.perf_counter_ns):
        # perf_counter: Python 3.12 monotonic() ticks at 15.625 ms on Windows.
        self.client = client
        self.channel = channel
        self.clock = now
        self.origin = self.clock()
        self.notifications = asyncio.Queue(maxsize=64)
        self.sends = deque()
        self.requests = {}
        self.timings = {}
        self.fragments = []
        self.fragment_count = 0
        self.seq = 0
        entrant = race.EntrantConfig("rider", token, channel,
                                     race.FeedInput("bench"),
                                     provenance_carriage="ble")
        config = race.RaceConfig("ble-bench", unix_at_zero=int(time.time()))
        policy = race.RacePolicy(accept_standing_vouch=True, default_t_code=0,
                                 line_t_code=0, pen_keepalives=1)
        self.server = race.RaceServer(config, [entrant], trust_ctx=context,
                                      policy=policy, emit=self._emit)
        self.entrant = self.server.entrants["rider"]

    def now(self):
        return (self.clock() - self.origin) // 1000

    def _emit(self, _conn, encoded):
        self.sends.append(pv.parse_record(encoded))

    def _notification(self, _sender, data):
        if not self.notifications.full():
            self.notifications.put_nowait((self.now(), bytes(data)))

    def _accept_fragment(self, frame):
        if len(frame) <= 4:
            raise ValueError("empty BLE object fragment")
        _, _, index, count = frame[:4]
        if index == 0:
            self.fragments = []
            self.fragment_count = count
        if not 1 <= count <= 16 or count != self.fragment_count or \
                index != len(self.fragments):
            raise ValueError("out-of-order BLE object fragment")
        self.fragments.append(frame)
        if len(self.fragments) == count:
            result = ble.join_object(self.fragments)
            self.fragments = []
            self.fragment_count = 0
            return result
        return None

    async def write(self, op, tid, body):
        started = self.now()
        for fragment in ble.fragment_request(op, body, self.client.mtu_size, tid):
            await self.client.write_gatt_char(ble.REQUEST_UUID, fragment, response=True)
        return started

    async def fetch(self, op, tid, body, expected_kind):
        started = await self.write(op, tid, body)
        async with asyncio.timeout(12):
            while True:
                received, fragment = await self.notifications.get()
                item = self._accept_fragment(fragment)
                if item is not None and item[0] == expected_kind:
                    self.timings["certificate" if op == pv.OP_GET_CERT else "statement"] = \
                        round((received - started) / 1000, 3)
                    return item[2]

    async def send_requests(self):
        while self.sends:
            record = self.sends.popleft()
            frame = pv.decode_request_frame(record.p)
            key = (frame.op, frame.transfer_id)
            parts = self.requests.setdefault(key, {})
            parts[frame.index] = frame
            if len(parts) == frame.count:
                op, tid, body = pv.join_request(parts.values())
                del self.requests[key]
                if op == pv.OP_RESEND:
                    raise RuntimeError("incomplete BLE transfer in bench run")
                started = await self.write(op, tid, body)
                if op == pv.OP_OPEN_SESSION:
                    self.timings["open_sent"] = started
                if op == pv.OP_SESSION_CTL and (body[0] >> 5 & 3) == pv.SUBOP_CLOSE:
                    self.timings.setdefault("close_sent", started)
            # For a multi-frame request the reference server waits for all
            # earlier frame results before emitting the last one. They are
            # acknowledged when the local bridge buffers them for BLE.
            now = self.now()
            self.server.handle_record("ble", pv.Sent(record.id, "acked", now // 1000), now)

    def receive(self, received, fragment):
        item = self._accept_fragment(fragment)
        if item is None:
            return
        kind, tid, data = item
        now = self.now()
        if kind == ble.BLE_KIND_SESSION:
            self.server.handle_ble_page("ble", data, now)
            return
        if kind == pv.KIND_STATUS:
            pages = (bytes((pv.PAGE_TRANSFER,)) + data,)
        else:
            if kind == ble.BLE_KIND_CLOSE:
                kind, subtype = pv.KIND_CLOSE, pv.STATEMENT_CLOSE
                label = "close"
            elif kind == pv.KIND_CERT:
                subtype, label = 0, "race_cert"
            elif kind == pv.KIND_STATEMENT and len(data) == pv.OPEN_OBJECT_LEN:
                subtype, label = pv.STATEMENT_OPEN, "open"
            elif kind == pv.KIND_STATEMENT and len(data) == pv.PLAIN_OBJECT_LEN:
                subtype, label = pv.STATEMENT_PLAIN, "race_stmt"
            else:
                raise ValueError("unknown BLE object kind or length")
            pages = pv.split_object(kind, tid, subtype, data)
            started = self.timings.get(f"{label}_sent")
            if started is not None:
                self.timings.setdefault(label, round((received - started) / 1000, 3))
        for page in pages:
            self.server.handle_record(
                "ble", pv.Rx(self.seq, self.channel, page, now // 1000), now)
            self.seq += 1

    def summaries(self):
        st = self.entrant
        return [{
            "state": record.vs.state,
            "checkpoints": [[cp.tick, cp.t_code, cp.accumulator] for cp in record.vs.checkpoints],
            "keepalive_echoes": [
                counter for counter in record.vs.echo_time
                if record.vs.sent[counter].kind == "keepalive"
            ],
            "close_verified": record.close_verified_at is not None,
            "final_verified": record.vs.final is not None,
            "failure_budget_used": record.vs.f_used,
            "released": record.release_sent_at is not None,
            "ended": record.ended,
        } for record in st.sessions]

    async def run(self, token, timeout):
        self.server.handle_record("ble", pv.Hello("provenance", token, "ble-bench"), self.now())
        self.server.gun(self.now())
        finished = False
        until = self.now() + int(timeout * 1_000_000)
        while self.now() < until:
            self.server.poll(self.now())
            await self.send_requests()
            try:
                received, fragment = await asyncio.wait_for(self.notifications.get(), 0.05)
            except TimeoutError:
                continue
            self.receive(received, fragment)
            for session in self.summaries():
                if session["released"] and session["close_verified"]:
                    await self.send_requests()
                    return
                if not finished and len(session["checkpoints"]) >= 4 and \
                        session["keepalive_echoes"]:
                    now = self.now()
                    self.server.finish("rider", now, now)
                    finished = True


async def bench(args):
    try:
        from bleak import BleakClient, BleakScanner
    except ImportError as exc:
        raise RuntimeError("install the optional Bleak package for the BLE bench") from exc

    device = await BleakScanner.find_device_by_address(args.address,
                                                     timeout=args.scan_timeout)
    if device is None:
        raise RuntimeError("BLE trainer not found")
    channel = pv.Channel(args.device_number, 0x11, args.transmission_type)
    token = secrets.token_bytes(16)
    date = int(time.time())
    context = trust.TrustContext(trust.MODE_DEMO, now=date,
                                 extra_batches=(fixtures.Fixtures().demo_batch,))
    async with BleakClient(device, services=[ble.SERVICE_UUID], timeout=30,
                           winrt={"use_cached_services": False}) as client:
        link = Link(client, channel, token, context)
        await client.start_notify(ble.OBJECT_UUID, link._notification)
        cert = await link.fetch(pv.OP_GET_CERT, 13, pv.get_cert_payload(), pv.KIND_CERT)
        nonce = secrets.token_bytes(pv.NONCE_LEN)
        stmt = await link.fetch(pv.OP_GET_STATEMENT, 14, pv.get_statement_payload(nonce),
                                pv.KIND_STATEMENT)
        chain = context.check_chain(cert, date, serving=channel.channel_id())
        checked = trust.check_statement(cert, channel.channel_id(), pv.STATEMENT_PLAIN,
                                        stmt, nonce=nonce)
        if not chain.accepted or not checked.valid:
            raise RuntimeError(f"certificate {chain.reasons}; statement {checked.reasons}")
        await link.run(token, args.timeout)
        sessions = link.summaries()
        passed = not link.entrant.faults and any(
            session["close_verified"] and session["final_verified"] and session["released"]
            and session["keepalive_echoes"] and not session["failure_budget_used"]
                    and any(right[0] == left[0] + 1 and right[1] == left[1] == 0
                            and right[2] > left[2]
                    for left, right in pairwise(session["checkpoints"]))
            for session in sessions
        )
        return {
            "passed": passed,
            "att_mtu": client.mtu_size,
            "request_to_object_ms": {k: v for k, v in link.timings.items()
                                     if not k.endswith("_sent")},
            "certificate": chain.to_obj(),
            "statement": checked.to_obj(),
            "sessions": sessions,
            "server_stats": dict(link.entrant.stats),
            "server_notes": list(link.entrant.notes)[-32:],
        }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--address", required=True, help="BLE address of the trainer")
    parser.add_argument("--device-number", type=int, required=True, help="ANT FE-C device number")
    parser.add_argument("--transmission-type", type=int, default=5)
    parser.add_argument("--timeout", type=float, default=45.0, help="race loop timeout in seconds")
    parser.add_argument("--scan-timeout", type=float, default=60.0,
                        help="seconds to look for the trainer's advertising (it advertises "
                             "once a second beside the ANT gate; 20 s scans missed it)")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args(argv)
    result = asyncio.run(bench(args))
    output = json.dumps(result, indent=2) + "\n"
    args.output.write_text(output, encoding="utf-8")
    print(output, end="")
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
