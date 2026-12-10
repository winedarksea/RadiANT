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


class SegmentReceiver:
    """A large object over BLE (12.3.16): its 12-byte descriptor, the kind-5
    segments, and GET_SEGMENTS repair once the segments go quiet. Clock-free
    (every instant is an argument, in microseconds) so it runs without a
    radio. At most `max_rounds` repair rounds and `max_requests` requests
    per object (the device's default cap is 16), then the object is given
    up and listed in `failed`.

    The device counts every accepted GET_SEGMENTS toward its cap, even one
    naming only segments still in its first pass (which it sends anyway,
    in ascending order). So until the last segment has arrived, and before
    any repair round, a stall must last `first_pass_quiet_us` (default four
    times `quiet_us`) before a repair is asked; after that `quiet_us`
    applies."""

    def __init__(self, *, quiet_us=1_500_000, first_pass_quiet_us=None,
                 max_rounds=4, max_requests=16, first_tid=1):
        self.quiet_us = quiet_us
        self.first_pass_quiet_us = (4 * quiet_us if first_pass_quiet_us is None
                                    else first_pass_quiet_us)
        self.max_rounds = max_rounds
        self.max_requests = max_requests
        self.tid = first_tid & 0x0F
        self.assembler = None
        self.last_us = 0
        self.highest = -1       # highest segment index held of this object
        self.rounds = 0
        self.requests = 0
        self.completed = []     # (kind, toggle, object bytes)
        self.failed = []        # (kind, toggle, missing segment indexes)
        self.duplicates = 0
        self.refused = 0

    def descriptor(self, kind, toggle, data, now_us):
        """A 12-byte descriptor under §12 `kind` and `toggle` starts an
        object, replacing any unfinished one (which is listed in `failed`).
        True when accepted; a descriptor that does not decode, or a toggle
        other than 0 or 1, is refused and changes nothing."""
        try:
            if toggle not in (0, 1):
                raise ValueError(f"descriptor under transfer id {toggle}")
            desc = pv.LargeObjectDescriptor.decode(data)
        except ValueError:      # MalformedError is a ValueError
            self.refused += 1
            return False
        a = self.assembler
        if a is not None and (a.kind, a.toggle, a.desc) == (kind, toggle, desc):
            return True         # the same object announced again: keep it
        if a is not None:
            self.failed.append((a.kind, a.toggle, a.missing()))
        self.assembler = pv.LargeObjectAssembler(kind, toggle, desc)
        self.last_us = now_us
        self.highest = -1
        self.rounds = 0
        self.requests = 0
        return True

    def segment(self, toggle, body, now_us):
        """One joined kind-5 body under envelope transfer ID `toggle`. The
        whole object when this segment completed it, else None. A body
        that does not decode, or names another object, is refused; a
        repeat of a held segment must match it (first copy wins)."""
        a = self.assembler
        try:
            seg = ble.decode_segment(body)
        except ValueError:
            self.refused += 1
            return None
        if a is None or (seg.kind, toggle, seg.object_length) != \
                (a.kind, a.toggle, a.desc.length):
            self.refused += 1
            return None
        repeat = seg.index in a.parts
        if not a.feed_segment(seg.index, seg.data):
            # A refused (differing) copy is not progress: it must not
            # postpone repair.
            self.refused += 1
            return None
        self.last_us = now_us
        self.highest = max(self.highest, seg.index)
        if repeat:
            self.duplicates += 1
            return None
        if not a.done():
            return None
        obj = a.object()
        self.completed.append((a.kind, a.toggle, obj))
        self.assembler = None
        return obj

    def repairs(self, now_us):
        """[(transfer id, GET_SEGMENTS payload)] to send now: every missing
        segment, once no segment has arrived for `quiet_us` (the first pass,
        or the last repair, is over); `first_pass_quiet_us` while the first
        pass may still be running (no round yet, last segment not seen).
        Each request takes a fresh transfer ID, so a re-ask of the same
        segments is not an exact repeat."""
        a = self.assembler
        if a is None:
            return []
        in_first_pass = self.rounds == 0 and self.highest < a.desc.segments - 1
        quiet = self.first_pass_quiet_us if in_first_pass else self.quiet_us
        if now_us - self.last_us < quiet:
            return []
        out = []
        if self.rounds < self.max_rounds:
            for payload in a.requests():
                if self.requests >= self.max_requests:
                    break
                out.append((self.tid, payload))
                self.tid = (self.tid + 1) & 0x0F
                self.requests += 1
        if not out:
            self.failed.append((a.kind, a.toggle, a.missing()))
            self.assembler = None
            return []
        self.rounds += 1
        self.last_us = now_us
        return out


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
        self.large = SegmentReceiver()
        self.write_errors = 0   # GET_SEGMENTS writes the device refused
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
        # The count is the envelope's one byte; nothing in 12.7 caps it
        # lower. A kind-5 segment body (260 B) is 17 fragments at MTU 23.
        if not 1 <= count <= ble.BLE_MAX_FRAGMENTS or count != self.fragment_count or \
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

    async def send_repairs(self):
        """GET_SEGMENTS for a large object's missing segments, when due. A
        write the device refuses (an ATT error, e.g. its request bucket) is
        counted in `write_errors` and the run goes on: the object's round
        and request caps still bound it. Caught broadly, since Bleak's
        error types differ by backend and Bleak is not imported here."""
        for tid, payload in self.large.repairs(self.now()):
            for fragment in ble.get_segments_writes(payload, tid, self.client.mtu_size):
                try:
                    await self.client.write_gatt_char(ble.REQUEST_UUID, fragment,
                                                      response=True)
                except Exception:   # noqa: BLE001 - bleak/WinRT/OS errors alike
                    self.write_errors += 1
                    break           # the rest of this request is moot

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
        if kind == ble.BLE_KIND_SEGMENT:
            # The race server has no large-object path (no suite 1 object is
            # one); a whole object is kept in self.large.completed.
            if self.large.segment(tid, data, now) is not None:
                started = self.timings.get("large_sent")
                if started is not None:
                    self.timings.setdefault(
                        "large", round((received - started) / 1000, 3))
            return
        if kind in (pv.KIND_CERT, pv.KIND_STATEMENT, ble.BLE_KIND_CLOSE) and \
                len(data) == pv.LOBJ_DESC_LEN:
            # BLE carries no subtype, so a descriptor (12.3.16) is told by
            # its length: no ordinary object is 12 bytes.
            logical = pv.KIND_CLOSE if kind == ble.BLE_KIND_CLOSE else kind
            if self.large.descriptor(logical, tid, data, now):
                self.timings.setdefault("large_sent", received)
            return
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
            await self.send_repairs()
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
        race_verified = not link.entrant.faults and any(
            session["close_verified"] and session["final_verified"] and session["released"]
            and session["keepalive_echoes"] and not session["failure_budget_used"]
                    and any(right[0] == left[0] + 1 and right[1] == left[1] == 0
                            and right[2] > left[2]
                    for left, right in pairwise(session["checkpoints"]))
            for session in sessions
        )
        # A large object given up, or still unfinished at the end, fails
        # the run even when the race itself verified.
        unfinished = link.large.assembler
        large_objects_ok = not link.large.failed and unfinished is None
        return {
            "passed": race_verified and large_objects_ok,
            "race_verified": race_verified,
            "large_objects_ok": large_objects_ok,
            "att_mtu": client.mtu_size,
            "request_to_object_ms": {k: v for k, v in link.timings.items()
                                     if not k.endswith("_sent")},
            "certificate": chain.to_obj(),
            "statement": checked.to_obj(),
            "sessions": sessions,
            "large_objects": {
                "completed": [[k, t, len(o)] for k, t, o in link.large.completed],
                "failed": link.large.failed,
                "unfinished": None if unfinished is None else
                [unfinished.kind, unfinished.toggle, unfinished.missing()],
                "duplicates": link.large.duplicates,
                "refused": link.large.refused,
                "write_errors": link.write_errors,
            },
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
    print(f"race_verified={result['race_verified']} "
          f"large_objects_ok={result['large_objects_ok']} "
          f"passed={result['passed']}")
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
