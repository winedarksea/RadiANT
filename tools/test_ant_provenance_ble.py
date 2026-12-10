# SPDX-License-Identifier: Apache-2.0
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ant_provenance_ble as ble  # noqa: E402


class BleCarriageTests(unittest.TestCase):
    def test_default_mtu_request_fragmentation(self):
        payload = bytes(range(80))
        frames = ble.fragment_request(4, payload)
        self.assertTrue(all(len(f) <= 20 for f in frames))
        self.assertEqual(b"".join(f[4:] for f in frames), payload)
        self.assertEqual([f[2] for f in frames], list(range(len(frames))))

    def test_object_round_trip(self):
        obj = bytes(range(139))
        packets = ble.fragment_object(1, 7, obj)
        self.assertTrue(all(len(p) <= 20 for p in packets))
        self.assertEqual(ble.join_object(packets), (1, 7, obj))

    def test_semantic_checkpoint_round_trip(self):
        cp = ble.Checkpoint(1, 0, 32768, 513, 0x12345678, b"12345678")
        encoded = cp.encode()
        self.assertEqual(len(encoded), 20)
        self.assertEqual(ble.Checkpoint.decode(encoded), cp)

    def test_ble_carriage_is_one_second_and_ant_default_is_unchanged(self):
        import ant_provenance_verifier as verifier
        self.assertEqual(verifier.ANT.c64_per_tick, 128)
        self.assertEqual(verifier.BLE.c64_per_tick, 64)
        self.assertEqual(verifier.BLE.bracket_widen_us, 1_250_000)

    def test_ble_checkpoint_uses_session_dispatcher(self):
        import ant_provenance_verifier as verifier
        class Session:
            state, slot = "active", 1
            denied = clock_fault = False
            def on_page(self, page, arrival):
                return [(page, arrival)]
        dv = verifier.DeviceVerifier(verifier.EntrantBudget(20), verifier.BLE)
        dv.add(Session())
        page = bytes((1, 1, 0)) + bytes(18)
        self.assertEqual(dv.on_page(page, 123), [(page, 123)])

    def test_device_verifier_default_preserves_explicit_session_carriage(self):
        import ant_provenance as pv
        import ant_provenance_verifier as verifier
        vs = verifier.VerifierSession(cert=None, serving=pv.Channel(1, 0x0B, 5),
                                      verifier_d=1, context_hash=bytes(15),
                                      requested_t=0, carriage=verifier.BLE)
        verifier.DeviceVerifier(verifier.EntrantBudget(20)).add(vs)
        self.assertEqual(vs.c64_per_tick, 64)

    def test_ble_rejects_truncated_ant_checkpoint(self):
        import ant_provenance as pv
        import ant_provenance_verifier as verifier
        vs = verifier.VerifierSession(cert=None, serving=pv.Channel(1, 0x0B, 5),
                                      verifier_d=1, context_hash=bytes(15),
                                      requested_t=0, carriage=verifier.BLE)
        vs.state, vs.slot = "active", 0
        old_ant = bytes((pv.PAGE_SESSION, 0)) + bytes(6)
        dv = verifier.DeviceVerifier(verifier.EntrantBudget(20))
        dv.add(vs)
        for verifier_path in (vs, dv):
            out = verifier_path.on_page(old_ant, 1)
            self.assertEqual(out[0].reason,
                             "BLE requires full semantic checkpoint")

    def test_full_field_checkpoint_is_one_candidate_and_verifies(self):
        import ant_provenance as pv
        import ant_provenance_verifier as verifier
        arrival = 1_000_000_000
        s = verifier.VerifierSession.restored(
            k_d2v=bytes(range(16)), slot=0, equipment=pv.CLASS_TRAINER,
            b=1000, t_a=1000, a_b=50_000, e_b=4, t_sched=[(0, 0)],
            carriage=verifier.BLE)
        s.set_d_hi(arrival, 1001 * 64 + 32)
        mi = pv.CheckpointInput(0, 1001, 0, 50_250, 4)
        cp = ble.Checkpoint(0, 0, 1001, 4, 50_250,
                            pv.full_tag(bytes(range(16)), mi)[:8])
        device_verifier = verifier.DeviceVerifier(
            verifier.EntrantBudget(20), verifier.BLE)
        device_verifier.add(s)
        out = device_verifier.on_page(b"\x01" + cp.encode(), arrival)[0]
        self.assertEqual((out.result, out.evaluations),
                         (verifier.VERIFIED, 1))
        self.assertEqual(s.checkpoints[-1].tick, 1001)

    def test_fake_gatt_short_race_reaches_verified_close(self):
        """Run a short device/model/server session through BLE envelopes."""
        import ant_provenance as pv
        import ant_race_server as race
        import ant_race_sim as sim

        spec = sim.RiderSpec("BLE", carriage="0x0B", prov_every=1,
                             calibration_limit_s=None,
                             provenance_carriage="ble")
        w = sim.World([spec], seed=4,
                      policy=race.RacePolicy(default_t_code=0,
                                             line_t_code=0,
                                             pen_keepalives=1))
        rider = w.riders["BLE"]
        st = w.server.entrants["BLE"]
        original_broadcast = rider.link.on_broadcast
        original_send = rider.relay.handle_server_line
        object_parts = {}
        gatt_writes = []
        gatt_notifications = []

        def handle_send(line):
            rec = pv.parse_record(line)
            if isinstance(rec, pv.Send):
                frame = pv.decode_request_frame(rec.p)
                # Model the BLE write envelope around each logical request
                # fragment while preserving the request identity and order.
                write = bytes((frame.op, frame.transfer_id, frame.index,
                               frame.count)) + frame.payload
                self.assertLessEqual(len(write), 20)
                gatt_writes.append(write)
                self.assertEqual(write[4:], frame.payload)
            original_send(line)

        def on_broadcast(channel, page):
            if page[0] == pv.PAGE_SESSION:
                dec = pv.decode_session_page(page)
                if isinstance(dec, pv.CheckpointPage):
                    device_session = rider.hooks.slots[dec.slot]
                    full = None
                    for _at, event, values in reversed(rider.hooks.log):
                        if event != "checkpoint" or values[0] != dec.slot:
                            continue
                        _, tick, code, energy, epoch = values
                        mi = pv.CheckpointInput(dec.slot, tick, code,
                                                energy, epoch)
                        if pv.checkpoint_page(device_session.keys.k_d2v,
                                              mi) == page:
                            full = ble.Checkpoint(
                                dec.slot, code, tick, epoch, energy,
                                pv.full_tag(device_session.keys.k_d2v, mi)[:8])
                            break
                    self.assertIsNotNone(full, "checkpoint maps to a device latch")
                    payload = b"\x01" + full.encode()
                else:
                    payload = bytes((dec.type,)) + page[1:]
                notifications = ble.fragment_object(
                    ble.BLE_KIND_SESSION, 0, payload, mtu=23)
                self.assertTrue(all(len(n) <= 20 for n in notifications))
                gatt_notifications.extend(notifications)
                kind, _tid, rebuilt = ble.join_object(notifications)
                self.assertEqual(kind, ble.BLE_KIND_SESSION)
                w.server.handle_ble_page(rider.conn, rebuilt, w.now)
                return
            if page[0] == pv.PAGE_TRANSFER:
                rf = pv.decode_response_frame(page)
                if rf.kind != pv.KIND_STATUS:
                    key = (rf.kind, rf.toggle)
                    parts = object_parts.setdefault(key, {})
                    parts[rf.index] = page
                    if rf.index == 0:
                        parts["count"] = pv.object_frame_count(rf.data[0])
                    if len([i for i in parts if isinstance(i, int)]) < \
                            parts.get("count", 99):
                        return
                    frames = [parts[i] for i in range(parts["count"])]
                    del object_parts[key]
                    kind, toggle, subtype, obj = pv.join_object(frames)
                    ble_kind = (ble.BLE_KIND_CLOSE if kind == pv.KIND_CLOSE
                                else kind)
                    notifications = ble.fragment_object(ble_kind, toggle,
                                                        obj, mtu=23)
                    self.assertTrue(all(len(n) <= 20 for n in notifications))
                    gatt_notifications.extend(notifications)
                    kind, toggle, obj = ble.join_object(notifications)
                    if kind == ble.BLE_KIND_CLOSE:
                        kind = pv.KIND_CLOSE
                    for response_page in pv.split_object(kind, toggle,
                                                         subtype, obj):
                        original_broadcast(channel, response_page)
                    return
            original_broadcast(channel, page)

        rider.link.on_broadcast = on_broadcast
        rider.relay.handle_server_line = handle_send
        w.finish_at("BLE", 50)
        w.run(5)
        w.server.gun(w.now)
        w.run(65)
        w.finish_feeds()
        w.run(15)
        self.assertTrue(st.sessions)
        record = w.server.entrants["BLE"].sessions[-1]
        self.assertGreaterEqual(len(record.vs.checkpoints), 2)
        self.assertTrue(record.vs.echo_time)
        self.assertIsNotNone(record.vs.close)
        self.assertIsNotNone(record.vs.final)
        self.assertIsNotNone(record.release_sent_at)
        self.assertTrue(gatt_writes)
        self.assertTrue(gatt_notifications)

    def test_rejects_short_tag_and_incomplete_object(self):
        with self.assertRaises(ValueError):
            ble.Checkpoint(0, 0, 0, 0, 0, b"short").encode()
        packets = ble.fragment_object(1, 0, b"long enough for fragments")
        with self.assertRaises(ValueError):
            ble.join_object(packets[:-1])


OBJ_LEN = 2500                      # 10 segments, the last 196 bytes
OBJ = bytes((i * 7 + (i >> 8)) & 0xFF for i in range(OBJ_LEN))


def segments(obj=OBJ):
    return [obj[i:i + ble.SEGMENT_LEN] for i in range(0, len(obj), ble.SEGMENT_LEN)]


class FakeClient:
    def __init__(self, mtu):
        self.mtu_size = mtu
        self.writes = []

    async def write_gatt_char(self, uuid, data, response):
        self.writes.append((uuid, bytes(data), response))


class RefusingClient(FakeClient):
    """A GATT client whose write fails as Bleak does on an ATT error."""

    async def write_gatt_char(self, uuid, data, response):
        self.writes.append((uuid, bytes(data), response))
        raise OSError("ATT error 0x13 (value not allowed)")


class FakeClock:
    def __init__(self):
        self.ns = 0

    def __call__(self):
        return self.ns


class LargeObjectBleTests(unittest.TestCase):
    """Kind-5 segments (12.3.16) and GET_SEGMENTS over the GATT envelope."""

    def setUp(self):
        import ant_provenance as pv
        self.pv = pv
        self.desc = pv.LargeObjectDescriptor(OBJ_LEN, 10, 66, 4096,
                                             bytes((0x34, 0x12, 0x0B, 0x0D)))

    def link(self, mtu):
        import time
        import ant_provenance_ble_race as br
        import ant_provenance_fixtures as fixtures
        import ant_provenance_trust as trust
        ctx = trust.TrustContext(trust.MODE_DEMO, now=int(time.time()),
                                 extra_batches=(fixtures.Fixtures().demo_batch,))
        clock = FakeClock()
        link = br.Link(FakeClient(mtu), self.pv.Channel(0x1234, 0x11, 5),
                       bytes(16), ctx, now=clock)
        return link, clock

    def notify(self, link, kind, toggle, body, mtu):
        """What the trainer sends for one transfer (ATT_MTU - 7 per
        fragment), through the bench's own fragment check."""
        frames = ble.fragment_object(kind, toggle, body, mtu=mtu)
        self.assertTrue(all(len(f) <= mtu - 3 for f in frames))
        for f in frames:
            link.receive(link.now(), f)
        return len(frames)

    def test_decode_segment(self):
        segs = segments()
        good = ble.segment_body(1, 3, OBJ_LEN, segs[3])
        self.assertEqual(ble.decode_segment(good),
                         ble.Segment(1, 3, OBJ_LEN, segs[3]))
        last = ble.segment_body(3, 9, OBJ_LEN, segs[9])
        self.assertEqual(len(ble.decode_segment(last).data), 196)
        for name, bad in (
                ("header only", good[:4]),
                ("short", good[:-1]),
                ("overlong", good + b"\x00"),
                ("padded last", last + bytes(4)),
                ("length fits the pages", ble.segment_body(1, 0, 190, OBJ[:190])),
                ("length over 16 KB", ble.segment_body(1, 0, 16385, segs[0])),
                ("index past the object", ble.segment_body(1, 10, OBJ_LEN, segs[9])),
                ("kind 2", ble.segment_body(2, 3, OBJ_LEN, segs[3])),
                ("kind 4 (the BLE close remap)",
                 ble.segment_body(4, 3, OBJ_LEN, segs[3]))):
            with self.subTest(name), self.assertRaises(ValueError):
                ble.decode_segment(bad)

    def test_decode_segment_length_boundaries(self):
        # 191: one segment of 191 bytes. 16384: 64 full segments.
        small = bytes(range(191))
        seg = ble.decode_segment(ble.segment_body(1, 0, 191, small))
        self.assertEqual((seg.index, seg.object_length, seg.data), (0, 191, small))
        with self.assertRaises(ValueError):
            ble.decode_segment(ble.segment_body(1, 1, 191, small[:1]))
        big = bytes(256)
        last = ble.decode_segment(ble.segment_body(0, 63, 16384, big))
        self.assertEqual((last.index, len(last.data)), (63, 256))
        with self.assertRaises(ValueError):
            ble.decode_segment(ble.segment_body(0, 63, 16384, big[:-1]))
        with self.assertRaises(ValueError):
            ble.decode_segment(ble.segment_body(0, 64, 16384, big))

    def test_get_segments_writes(self):
        payload = self.pv.get_segments_payload(self.pv.KIND_STATEMENT, 1, 9, 1)
        (write,) = ble.get_segments_writes(payload, 7)
        self.assertEqual(write, bytes((6, 7, 0, 1)) + payload)
        for bad, tid in ((payload[:4], 0), (bytes((0x30,)) + payload[1:], 0),
                         (bytes((0x80,)) + payload[1:], 0),
                         (payload[:2] + bytes(3), 0), (payload, 16)):
            with self.subTest(bad=bad.hex(), tid=tid), self.assertRaises(ValueError):
                ble.get_segments_writes(bad, tid)

    def test_get_segments_first_segment_boundary(self):
        payload = self.pv.get_segments_payload(self.pv.KIND_CERT, 0, 63, 1)
        self.assertEqual(payload[1], 63)
        (write,) = ble.get_segments_writes(payload, 0)
        self.assertEqual(write[4:], payload)
        with self.assertRaises(self.pv.MalformedError):
            self.pv.get_segments_payload(self.pv.KIND_CERT, 0, 64, 1)
        with self.assertRaises(ValueError):
            ble.get_segments_writes(payload[:1] + bytes((64,)) + payload[2:], 0)

    def test_full_reassembly_through_fragments_at_mtu_23_and_247(self):
        # MTU 23: 16-byte fragments, so a full segment body (260 B) is 17
        # fragments and the last (200 B) 13. MTU 247: 2 and 1.
        for mtu, full, tail in ((23, 17, 13), (247, 2, 1)):
            with self.subTest(mtu=mtu):
                link, _ = self.link(mtu)
                self.notify(link, self.pv.KIND_STATEMENT, 1, self.desc.encode(), mtu)
                counts = [self.notify(link, ble.BLE_KIND_SEGMENT, 1,
                                      ble.segment_body(1, i, OBJ_LEN, s), mtu)
                          for i, s in enumerate(segments())]
                self.assertEqual(counts, [full] * 9 + [tail])
                self.assertEqual(link.large.completed,
                                 [(self.pv.KIND_STATEMENT, 1, OBJ)])
                self.assertIsNone(link.large.assembler)

    def test_large_close_descriptor_uses_the_ble_close_kind(self):
        link, _ = self.link(23)
        self.notify(link, ble.BLE_KIND_CLOSE, 0, self.desc.encode(), 23)
        for i, s in enumerate(segments()):
            self.notify(link, ble.BLE_KIND_SEGMENT, 0,
                        ble.segment_body(self.pv.KIND_CLOSE, i, OBJ_LEN, s), 23)
        self.assertEqual(link.large.completed, [(self.pv.KIND_CLOSE, 0, OBJ)])

    def test_missing_segments_are_repaired_with_get_segments(self):
        import asyncio
        link, clock = self.link(23)
        segs = segments()
        self.notify(link, self.pv.KIND_CERT, 0, self.desc.encode(), 23)
        for i, s in enumerate(segs):
            if i not in (1, 4, 7, 9):
                self.notify(link, ble.BLE_KIND_SEGMENT, 0,
                            ble.segment_body(0, i, OBJ_LEN, s), 23)
        # Not yet quiet: nothing asked. The last segment (9) never came, so
        # the first pass may still be running: 2 s is not quiet enough.
        asyncio.run(link.send_repairs())
        self.assertEqual(link.client.writes, [])
        clock.ns += 2_000_000_000
        asyncio.run(link.send_repairs())
        self.assertEqual(link.client.writes, [])
        clock.ns += 4_000_000_000
        asyncio.run(link.send_repairs())
        want = self.pv.get_segments_payload(self.pv.KIND_CERT, 0, 1, 0b101001001)
        self.assertEqual(want, bytes((0x00, 1, 0x49, 0x01, 0x00)))
        self.assertEqual(link.client.writes,
                         [(ble.REQUEST_UUID, bytes((6, 1, 0, 1)) + want, True)])
        # Segment 4 comes back; 1, 7 and 9 are lost again. The next round
        # names only those, under a new transfer id.
        self.notify(link, ble.BLE_KIND_SEGMENT, 0,
                    ble.segment_body(0, 4, OBJ_LEN, segs[4]), 23)
        clock.ns += 2_000_000_000
        asyncio.run(link.send_repairs())
        want2 = self.pv.get_segments_payload(self.pv.KIND_CERT, 0, 1, 0b101000001)
        self.assertEqual(link.client.writes[1][1], bytes((6, 2, 0, 1)) + want2)
        for i in (1, 7, 9):
            self.notify(link, ble.BLE_KIND_SEGMENT, 0,
                        ble.segment_body(0, i, OBJ_LEN, segs[i]), 23)
        self.assertEqual(link.large.completed, [(self.pv.KIND_CERT, 0, OBJ)])
        clock.ns += 2_000_000_000
        asyncio.run(link.send_repairs())
        self.assertEqual(len(link.client.writes), 2, "asked after completion")

    def test_same_missing_set_is_reasked_under_a_new_transfer_id(self):
        import ant_provenance_ble_race as br
        r = br.SegmentReceiver(quiet_us=1000, first_pass_quiet_us=1000,
                               max_rounds=3)
        r.descriptor(self.pv.KIND_CERT, 1, self.desc.encode(), 0)
        reqs = [r.repairs(t) for t in (1000, 1500, 2000, 3000, 4000)]
        self.assertEqual([len(q) for q in reqs], [1, 0, 1, 1, 0])
        tids = [q[0][0] for q in reqs if q]
        payloads = {q[0][1] for q in reqs if q}
        self.assertEqual(tids, [1, 2, 3])
        self.assertEqual(payloads,
                         {self.pv.get_segments_payload(0, 1, 0, 0x3FF)})
        # The rounds ran out: given up, nothing more asked.
        self.assertEqual(r.failed, [(self.pv.KIND_CERT, 1, list(range(10)))])
        self.assertIsNone(r.assembler)

    def test_request_cap_bounds_a_round(self):
        import ant_provenance_ble_race as br
        desc = self.pv.LargeObjectDescriptor(16384, 64, 66, 4096, bytes(4))
        r = br.SegmentReceiver(quiet_us=0, max_requests=4)
        r.descriptor(self.pv.KIND_STATEMENT, 0, desc.encode(), 0)
        first = r.repairs(0)
        self.assertEqual([p[1] for _, p in first], [0, 24, 48])
        self.assertEqual(len(r.repairs(0)), 1)      # the fourth request
        self.assertEqual(r.repairs(0), [])
        self.assertEqual(len(r.failed), 1)

    def test_duplicate_and_foreign_segments(self):
        import ant_provenance_ble_race as br
        r = br.SegmentReceiver()
        segs = segments()
        self.assertIsNone(r.segment(0, ble.segment_body(0, 0, OBJ_LEN, segs[0]), 0))
        self.assertEqual(r.refused, 1, "a segment before its descriptor")
        r.descriptor(self.pv.KIND_CERT, 0, self.desc.encode(), 0)
        body = ble.segment_body(0, 2, OBJ_LEN, segs[2])
        self.assertIsNone(r.segment(0, body, 1))
        self.assertIsNone(r.segment(0, body, 2))
        self.assertEqual(r.duplicates, 1)
        # A differing copy of a held segment is refused; the first stays.
        self.assertIsNone(r.segment(0, ble.segment_body(0, 2, OBJ_LEN, bytes(256)), 3))
        # Another toggle, kind or length names another object.
        self.assertIsNone(r.segment(1, ble.segment_body(0, 3, OBJ_LEN, segs[3]), 4))
        self.assertIsNone(r.segment(0, ble.segment_body(1, 3, OBJ_LEN, segs[3]), 4))
        self.assertIsNone(r.segment(0, ble.segment_body(0, 3, 2600, segs[3]), 4))
        self.assertIsNone(r.segment(0, body[:-1], 4))
        self.assertEqual(r.refused, 6)
        out = None
        for i, s in enumerate(segs):
            out = r.segment(0, ble.segment_body(0, i, OBJ_LEN, s), 5) or out
        self.assertEqual(out, OBJ)
        self.assertEqual(r.duplicates, 2)

    def test_first_pass_stall_waits_for_the_long_quiet(self):
        import ant_provenance_ble_race as br
        r = br.SegmentReceiver(quiet_us=1000)
        self.assertEqual(r.first_pass_quiet_us, 4000)
        segs = segments()
        r.descriptor(self.pv.KIND_CERT, 0, self.desc.encode(), 0)
        for i in range(5):                          # stalls after segment 4
            r.segment(0, ble.segment_body(0, i, OBJ_LEN, segs[i]), 100)
        self.assertEqual(r.repairs(1100), [])
        self.assertEqual(r.repairs(4099), [])
        (req,) = r.repairs(4100)
        self.assertEqual(req[1], self.pv.get_segments_payload(0, 0, 5, 0x1F))
        # Once a round has gone out the first pass is over: normal quiet.
        self.assertEqual(r.repairs(5099), [])
        self.assertEqual(len(r.repairs(5100)), 1)

    def test_after_the_last_segment_the_normal_quiet_applies(self):
        import ant_provenance_ble_race as br
        r = br.SegmentReceiver(quiet_us=1000)
        segs = segments()
        r.descriptor(self.pv.KIND_CERT, 0, self.desc.encode(), 0)
        for i, s in enumerate(segs):
            if i != 3:
                r.segment(0, ble.segment_body(0, i, OBJ_LEN, s), 100)
        self.assertEqual(r.highest, 9)
        self.assertEqual(r.repairs(1099), [])
        (req,) = r.repairs(1100)
        self.assertEqual(req[1], self.pv.get_segments_payload(0, 0, 3, 1))

    def test_replaced_descriptor_lands_in_failed(self):
        import ant_provenance_ble_race as br
        r = br.SegmentReceiver()
        segs = segments()
        self.assertTrue(r.descriptor(self.pv.KIND_CERT, 0, self.desc.encode(), 0))
        r.segment(0, ble.segment_body(0, 0, OBJ_LEN, segs[0]), 1)
        self.assertTrue(r.descriptor(self.pv.KIND_STATEMENT, 1, self.desc.encode(), 2))
        self.assertEqual(r.failed, [(self.pv.KIND_CERT, 0, list(range(1, 10)))])
        self.assertEqual((r.assembler.kind, r.assembler.toggle),
                         (self.pv.KIND_STATEMENT, 1))
        self.assertEqual(r.highest, -1)

    def test_repeated_descriptor_keeps_the_object(self):
        import ant_provenance_ble_race as br
        r = br.SegmentReceiver()
        segs = segments()
        self.assertTrue(r.descriptor(self.pv.KIND_CERT, 0, self.desc.encode(), 0))
        held = r.assembler
        r.segment(0, ble.segment_body(0, 0, OBJ_LEN, segs[0]), 1)
        self.assertTrue(r.descriptor(self.pv.KIND_CERT, 0, self.desc.encode(), 2))
        self.assertIs(r.assembler, held)
        self.assertEqual(r.failed, [])
        self.assertIn(0, held.parts)

    def test_malformed_descriptor_and_bad_toggle_are_refused(self):
        import ant_provenance_ble_race as br
        r = br.SegmentReceiver()
        good = self.desc.encode()
        r.descriptor(self.pv.KIND_CERT, 0, good, 0)
        held = r.assembler
        for name, toggle, data in (
                ("reserved bytes", 0, good[:10] + b"\x01\x00"),
                ("segment count", 0, good[:2] + bytes((9,)) + good[3:]),
                ("length 190", 0, (190).to_bytes(2, "little") + bytes((1,)) + good[3:]),
                ("short", 0, good[:11]),
                ("toggle 2", 2, good),
                ("toggle 15", 15, good)):
            with self.subTest(name):
                self.assertFalse(r.descriptor(self.pv.KIND_CERT, toggle, data, 5))
        self.assertEqual(r.refused, 6)
        self.assertIs(r.assembler, held, "a refused descriptor replaced the object")
        self.assertEqual(r.failed, [])
        # Through the link: no raise, no timing.
        link, _ = self.link(23)
        self.notify(link, self.pv.KIND_CERT, 2, good, 23)
        self.notify(link, self.pv.KIND_CERT, 0, good[:10] + b"\xff\xff", 23)
        self.assertEqual(link.large.refused, 2)
        self.assertIsNone(link.large.assembler)
        self.assertNotIn("large_sent", link.timings)

    def test_refused_write_is_counted_and_the_run_goes_on(self):
        import asyncio
        link, clock = self.link(23)
        link.client = RefusingClient(23)
        link.large.max_rounds = 2
        self.notify(link, self.pv.KIND_CERT, 0, self.desc.encode(), 23)
        clock.ns += 6_000_000_000
        asyncio.run(link.send_repairs())
        self.assertEqual((link.write_errors, len(link.client.writes)), (1, 1))
        clock.ns += 2_000_000_000
        asyncio.run(link.send_repairs())
        self.assertEqual(link.write_errors, 2)
        # The round cap still bounds it: given up, nothing more written.
        clock.ns += 2_000_000_000
        asyncio.run(link.send_repairs())
        self.assertEqual(link.write_errors, 2)
        self.assertEqual(len(link.large.failed), 1)
        self.assertIsNone(link.large.assembler)

    def test_refused_differing_copy_does_not_postpone_repair(self):
        import ant_provenance_ble_race as br
        r = br.SegmentReceiver(quiet_us=1000)
        segs = segments()
        r.descriptor(self.pv.KIND_CERT, 0, self.desc.encode(), 0)
        for i, s in enumerate(segs):
            if i != 5:
                r.segment(0, ble.segment_body(0, i, OBJ_LEN, s), 100)
        self.assertIsNone(r.segment(0, ble.segment_body(0, 2, OBJ_LEN, bytes(256)), 900))
        self.assertEqual((r.refused, r.last_us), (1, 100))
        self.assertEqual(len(r.repairs(1100)), 1)

    def test_bench_accepts_more_than_16_fragments(self):
        link, _ = self.link(23)
        frames = ble.fragment_object(ble.BLE_KIND_SEGMENT, 0,
                                     ble.segment_body(1, 0, OBJ_LEN, OBJ[:256]))
        self.assertEqual(len(frames), 17)
        results = [link._accept_fragment(f) for f in frames]
        self.assertEqual(results[:-1], [None] * 16)
        self.assertEqual(results[-1][0], ble.BLE_KIND_SEGMENT)


if __name__ == "__main__":
    unittest.main()
