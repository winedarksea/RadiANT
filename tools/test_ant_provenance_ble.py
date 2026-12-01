import unittest

from tools import ant_provenance_ble as ble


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
        dv = verifier.DeviceVerifier(verifier.EntrantBudget(20), verifier.BLE)
        dv.add(vs)
        old_ant = bytes((pv.PAGE_SESSION, 0)) + bytes(6)
        out = dv.on_page(old_ant, 1)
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

    def test_rejects_short_tag_and_incomplete_object(self):
        with self.assertRaises(ValueError):
            ble.Checkpoint(0, 0, 0, 0, 0, b"short").encode()
        packets = ble.fragment_object(1, 0, b"long enough for fragments")
        with self.assertRaises(ValueError):
            ble.join_object(packets[:-1])


if __name__ == "__main__":
    unittest.main()
