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
        from tools import ant_provenance_verifier as verifier
        self.assertEqual(verifier.ANT.c64_per_tick, 128)
        self.assertEqual(verifier.BLE.c64_per_tick, 64)
        self.assertEqual(verifier.BLE.bracket_widen_us, 1_250_000)

    def test_ble_checkpoint_uses_session_dispatcher(self):
        from tools import ant_provenance_verifier as verifier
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
        from tools import ant_provenance as pv
        from tools import ant_provenance_verifier as verifier
        vs = verifier.VerifierSession(cert=None, serving=pv.Channel(1, 0x0B, 5),
                                      verifier_d=1, context_hash=bytes(15),
                                      requested_t=0, carriage=verifier.BLE)
        verifier.DeviceVerifier(verifier.EntrantBudget(20)).add(vs)
        self.assertEqual(vs.c64_per_tick, 64)

    def test_ble_rejects_truncated_ant_checkpoint(self):
        from tools import ant_provenance as pv
        from tools import ant_provenance_verifier as verifier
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
        from tools import ant_provenance as pv
        from tools import ant_provenance_verifier as verifier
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


if __name__ == "__main__":
    unittest.main()
