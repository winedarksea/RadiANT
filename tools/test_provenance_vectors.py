#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Frozen-vector tests for provenance vector set 1 (package 4a-model).

    python -m unittest tools.test_provenance_vectors   (from the repo root)

1. The set is FROZEN: every file listed in tools/vectors/provenance/set1/
   FROZEN (and examples.md) still has the SHA-256 recorded there, and the
   generator reproduces the files byte for byte (`--check`).
2. The device model still produces every scripted vector's expected output
   (replayed from the JSON on disk, not regenerated).
3. What each vector claims is checked from its bytes with the codec alone:
   signatures verify under the right labels, hashes and session keys
   recompute, energy queries match an independent integration, the
   transport outputs decode to the objects, statuses and orders the
   vector's `covers` names, and the schedules keep F1 to F5 and C1, C2.
"""

from __future__ import annotations

import json
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import gen_provenance_vectors as gen  # noqa: E402
import radiant_p256 as p256  # noqa: E402

HZ = 32768


def load(name):
    with open(os.path.join(gen.OUT_DIR, name), "rb") as f:
        return json.loads(f.read().decode("utf-8"))


def scenario(file, name):
    for v in load(file)["scenarios"]:
        if v["name"] == name:
            return v
    raise KeyError(name)


def offered(v):
    """The pages a scenario put on the air, bytes, in order."""
    return [bytes.fromhex(h) for _, h in v["expect"]["offers"] if h]


def kind_of(page):
    if page[0] == pv.PAGE_SESSION:
        return "session"
    return page[1] >> 6


def statuses(v):
    return [(s.status, s.request_op_byte, s.detail) for s in
            (pv.StatusFrame.decode(p) for p in offered(v)
             if p[0] == pv.PAGE_TRANSFER and kind_of(p) == pv.KIND_STATUS)]


def frames_of(v, kind, toggle=None):
    return [p for p in offered(v) if p[0] == pv.PAGE_TRANSFER
            and kind_of(p) == kind
            and (toggle is None or (p[1] >> 5) & 1 == toggle)]


def index(p):
    return p[1] & 0x1F


class TestFrozen(unittest.TestCase):
    def test_files_match_frozen_digests(self):
        frozen = gen.frozen_digests()
        want = set(gen.FROZEN_FILES) | {"../examples.md"}
        self.assertEqual(set(frozen), want)
        for name, digest in frozen.items():
            path = os.path.normpath(os.path.join(gen.OUT_DIR, name))
            self.assertEqual(gen.digest(gen.read_text(path)), digest,
                             "%s changed after vector set 1 was frozen: a "
                             "frozen byte needs the owner" % name)

    def test_generator_reproduces_the_set(self):
        self.assertEqual(gen.main(["--check"]), 0)

    def test_every_vector_names_its_set_and_params(self):
        for name in gen.FROZEN_FILES:
            data = load(name)
            self.assertEqual(data["set"], gen.SET)
        for file in ("latch.json", "transport.json"):
            for v in load(file)["scenarios"]:
                self.assertTrue(v["covers"], v["name"])
                # The provisional values a scripted vector depends on are
                # explicit inputs (12.5).
                self.assertIn("hold", v["params"])
                self.assertIn("sign_window", v["params"])


class TestReplay(unittest.TestCase):
    def test_model_reproduces_every_scripted_vector(self):
        for file in ("latch.json", "transport.json"):
            for v in load(file)["scenarios"]:
                got = gen.run_script(v)
                got = json.loads(json.dumps(got))
                self.assertEqual(got, v["expect"], v["name"])


class TestCHarness(unittest.TestCase):
    """The C harness's inputs (radiant/tests/prov_set1_vectors.h) are
    generated from the frozen set by tools/gen_provenance_c_vectors.py."""

    def test_c_header_is_generated_from_the_frozen_set(self):
        import gen_provenance_c_vectors as genc
        self.assertEqual(genc.main(["--check"]), 0)

    def test_the_recorded_dispatch_is_run_script(self):
        """The generator's copy of run_script's dispatch, which records the
        signing instants, reproduces every scripted vector, and records one
        signature per signed statement the vector sends."""
        import gen_provenance_c_vectors as genc
        for file in ("latch.json", "transport.json"):
            for v in load(file)["scenarios"]:
                got, signs = genc.replay(v)
                self.assertEqual(json.loads(json.dumps(got)), v["expect"],
                                 v["name"])
                opened = sum(1 for c in v["expect"]["calls"]
                             if c[1] == "session_opened")
                self.assertGreaterEqual(len(signs), opened, v["name"])


class TestObjects(unittest.TestCase):
    def setUp(self):
        self.o = load("objects.json")
        self.root = bytes.fromhex(self.o["keys"]["root"]["public"])

    def test_keys_are_registered_development_keys(self):
        import ant_provenance_devkeys as devkeys
        for name, k in self.o["keys"].items():
            pub = pv.compressed_of(int(k["private"], 16))
            self.assertEqual(pub.hex(), k["public"])
            self.assertIn(k["public"], devkeys.DEVELOPMENT_KEYS_HEX, name)

    def test_labels(self):
        for name, lab in load("labels.json")["labels"].items():
            raw = bytes.fromhex(lab["hex"])
            self.assertEqual(len(raw), 32)
            self.assertEqual(raw.rstrip(b"\x00").decode("ascii"),
                             lab["text"])
            self.assertEqual(raw, pv.LABELS[name])

    def test_chain_and_hashes(self):
        batch = bytes.fromhex(self.o["batch"]["cert"])
        cert = bytes.fromhex(self.o["certificate"]["cert"])
        lb, lc = pv.LABELS["label_batch"], pv.LABELS["label_cert"]
        self.assertTrue(pv.verify(self.root, lb + batch[:56], batch[56:]))
        self.assertTrue(pv.verify(batch[23:56], lc + cert[:56], cert[56:]))
        self.assertEqual(p256.sha256(lc + cert[:56]).hex(),
                         self.o["certificate"]["cert_hash"])
        self.assertEqual(p256.sha256(lb + batch[:56]).hex(),
                         self.o["batch"]["batch_hash"])
        self.assertEqual(p256.sha256(cert[23:56]).hex(),
                         self.o["certificate"]["key_fingerprint"])

    def test_statements_verify_under_their_labels(self):
        cert = bytes.fromhex(self.o["certificate"]["cert"])
        pub = cert[23:56]
        want = {"plain": "label_stmt", "plain_negative": "label_stmt_neg",
                "open": "label_stmt", "close": "label_close",
                "close_negative": "label_close_neg"}
        sub = {"plain": 0, "plain_negative": 0, "open": 1, "close": 2,
               "close_negative": 2}
        for name, st in self.o["statements"].items():
            tbs = bytes.fromhex(st["tbs"])
            obj = bytes.fromhex(st["object"])
            self.assertEqual(tbs[:32], pv.LABELS[want[name]], name)
            self.assertEqual(tbs[32:64].hex(),
                             self.o["certificate"]["cert_hash"])
            self.assertEqual(tbs[68], sub[name])
            self.assertTrue(pv.verify(pub, tbs, obj[-64:]), name)
            m = bytes.fromhex(st["manifest"]["hex"])
            self.assertIn(m, tbs)
            self.assertEqual(obj[:54], m)
        op = self.o["statements"]["open"]
        tbs = bytes.fromhex(op["tbs"])
        self.assertEqual(p256.sha256(tbs).hex(), op["open_hash"])
        self.assertTrue(pv.verify(pub, tbs,
                                  bytes.fromhex(op["malleated_signature"])))
        vd = int(self.o["keys"]["verifier-ephemeral-0"]["private"], 16)
        eph = bytes.fromhex(op["object"])[54:87]
        z = pv.ecdh_verifier(vd, eph)
        self.assertEqual(z.hex(), op["z"])
        keys = pv.derive_session_keys(z, bytes.fromhex(op["open_hash"]))
        self.assertEqual((keys.k_d2v.hex(), keys.k_v2d.hex()),
                         (op["k_d2v"], op["k_v2d"]))
        close = bytes.fromhex(self.o["statements"]["close"]["tbs"])
        self.assertEqual(close[70:102].hex(), op["open_hash"])

    def test_mac_tags(self):
        k = {"k_d2v": bytes.fromhex(self.o["statements"]["open"]["k_d2v"]),
             "k_v2d": bytes.fromhex(self.o["statements"]["open"]["k_v2d"])}
        import radiant_crypto
        for m in self.o["mac"]:
            data = bytes.fromhex(m["input"])
            tag = radiant_crypto.cmac(k[m["key"]], data)
            self.assertEqual(tag.hex(), m["tag"])
            self.assertEqual(tag[:4].hex(), m["ant_tag"])
            self.assertEqual(data[0], 0x07)
            if "page" in m:
                self.assertEqual(bytes.fromhex(m["page"])[4:8], tag[:4])
            else:
                self.assertEqual(bytes.fromhex(
                    m["session_ctl_payload"])[1:5], tag[:4])

    def test_frame_sequences_decode(self):
        r = self.o["responses"]
        cert = bytes.fromhex(self.o["certificate"]["cert"])
        self.assertEqual(len(r["certificate"]), 21)
        self.assertEqual(pv.join_object([bytes.fromhex(f) for f in
                                         r["certificate"]])[3], cert)
        self.assertEqual([len(r[k]) for k in ("plain", "open", "close")],
                         [20, 26, 22])
        for name, frames in self.o["requests"].items():
            decoded = [pv.decode_request_frame(bytes.fromhex(f))
                       for f in frames]
            self.assertEqual(len(decoded), decoded[0].count, name)


class TestEnergy(unittest.TestCase):
    def test_queries_match_an_independent_integration(self):
        for case in load("energy.json")["cases"]:
            ups, end = [], 0
            for seg in case["segments"]:
                end += seg.get("gap", 0)
                for _ in range(seg["count"]):
                    end += seg["dt"]
                    ups.append((end - seg["dt"], end, seg["value"]))
            for x, e in case["queries"]:
                raw = sum(v * max(0, min(b, x) - a) for a, b, v in ups)
                self.assertEqual(e, (raw // HZ) % (1 << 32), case["name"])
            self.assertEqual(case["raw_total"],
                             sum(v * (b - a) for a, b, v in ups))
        hour = load("energy.json")["cases"][0]
        self.assertLessEqual(abs(hour["queries"][0][1] - 10800), 1)


def transfer_frames(v):
    """Offered page 0xF6 frames as (kind, toggle, index) triples."""
    return [(kind_of(p), (p[1] >> 5) & 1, index(p)) for p in offered(v)
            if p[0] == pv.PAGE_TRANSFER]


def session_pages(v):
    return [p for p in offered(v) if p[0] == pv.PAGE_SESSION]


class TestTransportClaims(unittest.TestCase):
    """What each transport vector's `covers` says, read from its bytes."""

    def test_probe_resend_stale(self):
        v = scenario("transport.json", "probe-resend-stale")
        cert = bytes.fromhex(load("objects.json")["certificate"]["cert"])
        first = frames_of(v, pv.KIND_CERT, 0)
        self.assertEqual([index(p) for p in first[:21]], list(range(21)))
        self.assertEqual(pv.join_object(first[:21])[3], cert)
        self.assertEqual([index(p) for p in first[21:]], [3, 7])
        self.assertEqual(statuses(v), [(2, 0x33, 2), (2, 0x34, 2)])
        second = frames_of(v, pv.KIND_CERT, 1)
        self.assertEqual(pv.join_object(second)[3], cert)

    def test_resend_cap(self):
        v = scenario("transport.json", "resend-cap")
        st = statuses(v)
        self.assertEqual(st[:6], [(2, 0x38 + i, 1) for i in range(6)])
        self.assertEqual(st[6:], [(4, 0x35, 255)])
        idx = [index(p) for p in frames_of(v, 0)]
        # A RESEND in the first pass (R45): frame 9 (unsent) ignored, frame
        # 1 (sent) queued behind the pass.
        self.assertEqual(idx[:22], list(range(21)) + [1])
        # Then 2 (its exact repeat ignored), 3, 4; the fifth RESEND is
        # refused.
        self.assertEqual(idx[22:], [2, 3, 4])

    def test_reassembly(self):
        v = scenario("transport.json", "reassembly")
        self.assertEqual(statuses(v), [(1, 0x43, 0), (1, 0x25, 0)])
        st0 = frames_of(v, pv.KIND_STATEMENT, 0)
        self.assertEqual([index(p) for p in st0], list(range(20)) + [19])
        st1 = frames_of(v, pv.KIND_STATEMENT, 1)
        self.assertEqual(len(st1), 20)
        nonce = bytes(range(16))
        obj = pv.PlainStatement.decode(pv.join_object(st1)[3])
        cert = pv.Certificate.decode(bytes.fromhex(
            load("objects.json")["certificate"]["cert"]))
        self.assertTrue(pv.verify(cert.public_key, obj.tbs(
            pv.cert_hash(cert.encode()), gen.SERVING, nonce), obj.signature))

    def test_statement_windows_preempt(self):
        v = scenario("transport.json", "statement-windows-preempt")
        self.assertEqual(statuses(v), [(1, 0x13, 0), (2, 0x34, 2),
                                       (4, 0x25, 3)])
        a = pv.PlainStatement.decode(pv.join_object(
            frames_of(v, pv.KIND_STATEMENT, 1))[3])
        b = pv.PlainStatement.decode(pv.join_object(
            frames_of(v, pv.KIND_STATEMENT, 0))[3])
        self.assertEqual((a.manifest.statement_counter,
                          b.manifest.statement_counter), (1, 2))
        self.assertEqual(a.manifest.accumulator, 2200)

    def test_refusals_status_bucket(self):
        v = scenario("transport.json", "refusals-status-bucket")
        # 0x71 inside 2 s of 0x01: unanswered; 0x14's status replaced by
        # 0x25's before it was sent.
        self.assertEqual(statuses(v), [(2, 0x01, 0), (2, 0xF2, 0),
                                       (2, 0x13, 1), (2, 0x25, 1)])
        self.assertEqual(len(frames_of(v, pv.KIND_CERT, 0)), 21)

    def test_open_held_per_slot(self):
        v = scenario("transport.json", "open-held-per-slot")
        self.assertEqual(statuses(v), [(1, 0x12, 0), (2, 0x35, 2),
                                       (2, 0x36, 2), (2, 0x47, 1),
                                       (4, 0x48, 2), (3, 0x4A, 0)])
        op = frames_of(v, pv.KIND_STATEMENT, 0)
        self.assertEqual([index(p) for p in op[:28]],
                         list(range(26)) + [0, 25])
        st0 = pv.OpeningStatement.decode(pv.join_object(op[:26])[3])
        st1 = pv.OpeningStatement.decode(pv.join_object(op[28:54])[3])
        self.assertEqual([(st0.slot, st0.t_code), (st1.slot, st1.t_code)],
                         [(0, 3), (1, 3)])
        ver = load("objects.json")
        opened = [c for c in v["expect"]["calls"]
                  if c[1] == "session_opened"]
        for st, which, call in ((st0, 0, opened[0]), (st1, 1, opened[1])):
            tbs = st.tbs(bytes.fromhex(ver["certificate"]["cert_hash"]),
                         gen.SERVING, pv.raw_of(gen.vector_key(
                             "verifier-ephemeral-%d" % which)), gen.CONTEXT)
            self.assertEqual(call[2][2], p256.sha256(tbs).hex())
        self.assertIn("checkpoint_refused",
                      [c[1] for c in v["expect"]["calls"]])
        self.assertEqual([p[1] for p in session_pages(v)],
                         [0x90, 0x03, 0x90, 0x90, 0x90] + [0xD0] * 4)

    def test_close_held_and_suspension(self):
        v = scenario("transport.json", "close-held-and-suspension")
        ks = transfer_frames(v)
        self.assertEqual(ks[:26], [(1, 0, i) for i in range(26)])
        self.assertEqual(ks[26:52], [(1, 1, i) for i in range(26)])
        ks = ks[52:]
        self.assertEqual(ks[:5], [(0, 0, i) for i in range(5)])
        self.assertEqual(ks[5:27], [(3, 1, i) for i in range(22)])
        self.assertEqual(ks[27:49], [(3, 0, i) for i in range(22)])
        self.assertEqual(ks[49], (2, 0, 0))                # BUSY, after
        self.assertEqual(ks[50:66], [(0, 0, i) for i in range(5, 21)])
        self.assertEqual(ks[66:73], [(3, 1, 21)] * 7)      # beyond the cap
        pages = [p for p in offered(v) if p[0] == pv.PAGE_TRANSFER][52:]
        self.assertEqual(pv.join_object(pages[5:27])[3],
                         gen.opaque_close(0, 40))
        self.assertEqual(pv.join_object(pages[27:49])[3],
                         gen.opaque_close(1, 41))
        self.assertEqual(pv.join_object(pages[94:116])[3],
                         gen.opaque_close(1, 41))
        self.assertEqual(statuses(v), [(1, 0x24, 0), (2, 0x3E, 2),
                                       (2, 0x3F, 2), (2, 0x30, 2)])
        self.assertIn("close_expired", [c[1] for c in v["expect"]["calls"]])

    def test_ranking_and_share(self):
        v = scenario("transport.json", "ranking-and-share")
        pages = offered(v)[60:]
        self.assertEqual([p[1] for p in pages[:6]], [0xA0, 0xB0] * 3)
        self.assertEqual([p[1] for p in pages[6:10]], [0xC0] * 4)
        ks = [(kind_of(p), (p[1] >> 5) & 1) for p in pages[10:]]
        self.assertEqual(ks[:22], [(3, 1)] * 22)           # the close
        self.assertEqual(ks[22], (2, 0))                   # status
        self.assertEqual(ks[23:49], [(1, 1)] * 26)         # held open, RESEND
        self.assertEqual(ks[49:70], [(0, 0)] * 21)         # the certificate
        self.assertEqual(pages[80], bytes.fromhex("f5e0010009090909"))
        self.assertIn("duplicate_refused",
                      [c[1] for c in v["expect"]["calls"]])
        tail = pages[81:]
        pattern = "".join("C" if p[0] == pv.PAGE_SESSION else "T"
                          for p in tail[:12])
        self.assertEqual(pattern, "CCTCCTCCTCCT")
        self.assertEqual(tail[12][1], 0x55)                # replaced

    def test_close_resend_floods(self):
        """R45 and R46: RESEND floods neither delay a close's first pass
        nor push the other slot's new close behind them."""
        v = scenario("transport.json", "close-resend-floods")
        ks = transfer_frames(v)[52:]
        # Slot 0's close: first pass 0..21 in order despite a RESEND of
        # frame 0 before every slot, then frame 0 for the RESENDs after it.
        self.assertEqual(ks[:22], [(3, 0, i) for i in range(22)])
        self.assertEqual(ks[22:24], [(3, 0, 0)] * 2)
        # Slot 1's close: its whole first pass before slot 0's repair.
        self.assertEqual(ks[24:46], [(3, 1, i) for i in range(22)])
        self.assertEqual(ks[46:48], [(3, 0, 0), (3, 0, 1)])
        # Both with repair frames: one from each in turn.
        self.assertEqual(ks[48:53], [(3, 1, 0), (3, 0, 2), (3, 1, 1),
                                     (3, 0, 3), (3, 1, 2)])
        self.assertEqual(ks[53:], [(3, 0, i) for i in range(4, 22)])
        pages = [p for p in offered(v) if p[0] == pv.PAGE_TRANSFER][52:]
        self.assertEqual(pv.join_object(pages[:22])[3],
                         gen.opaque_close(0, 40))
        self.assertEqual(pv.join_object(pages[24:46])[3],
                         gen.opaque_close(1, 41))

    def test_holds_and_refused_writes(self):
        v = scenario("transport.json", "holds-and-refused-writes")
        first = frames_of(v, 0, 0)
        self.assertEqual([index(p) for p in first],
                         [0, 0, 0] + list(range(21)) + list(range(2, 12)))
        self.assertEqual(len(frames_of(v, 0, 1)), 21)
        self.assertEqual(statuses(v), [(2, 0x3C, 2), (2, 0x35, 2)])

    def test_session_ctl_carriage(self):
        v = scenario("transport.json", "session-ctl-carriage")
        ctl = [bytes.fromhex(c[2]) for c in v["expect"]["calls"]
               if c[1] == "session_ctl"]
        self.assertEqual([f[2] & 0x0F for f in ctl], [4, 4, 7, 8, 12])
        self.assertTrue(all(f[3] >> 7 == 0 and (f[3] >> 5) & 3 == 0
                            for f in ctl))
        self.assertEqual(statuses(v), [(2, 0x56, 1)])


class TestLatchClaims(unittest.TestCase):
    def latched(self, name):
        v = scenario("latch.json", name)
        return v, {lt[0]: lt for lt in v["expect"]["latched"]}

    def test_rule1_exact(self):
        v, lt = self.latched("rule1-exact-energy")
        ups = [e for e in v["events"] if e["op"] == "update"]
        for n in range(1, 11):
            b = n * 65536
            raw = 0
            for e in ups:
                end = e.get("end", e["at"])
                raw += e["value"] * max(0, min(end, b) - (end - e["dt"]))
            self.assertEqual(lt[n][1], raw // HZ, n)
            self.assertEqual(lt[n][3], "update")

    def test_rule2_and_rule3(self):
        v, lt = self.latched("rule2-coast-session-open")
        self.assertEqual(lt[2][3], "transmit")
        self.assertGreaterEqual(lt[2][2], 4 * 65536)       # opened at 8 s
        for n in range(4, 9):
            self.assertGreaterEqual(lt[n][2], n * 65536 + HZ)
            self.assertEqual(lt[n][1], 600)
        v, lt = self.latched("rule3-statement-latch")
        self.assertEqual((lt[1][1], lt[1][3]), (300, "update"))
        self.assertEqual((lt[7][2], lt[7][3]), (7 * 65536 + 8192, "sign"))

    def test_settings_epoch_and_dev_norm(self):
        v, lt = self.latched("rule4-settings-and-epoch")
        rec = {n: pv.SettingsRecord.decode(bytes.fromhex(x[5]), 1)
               for n, x in lt.items()}
        self.assertEqual((rec[1].left_gain, rec[1].epoch), (10000, 0))
        self.assertEqual((rec[2].left_gain, rec[2].reported_kind,
                          rec[2].epoch, rec[2].first_affected_tick),
                         (11000, 1, 1, 2))
        self.assertEqual((rec[5].epoch, rec[5].cal_over_air, rec[5].cal_age),
                         (2, 1, 1))
        self.assertEqual((rec[7].epoch, rec[7].auto_zero_on), (3, 0))
        v, lt = self.latched("dev-norm-epoch")
        epochs = [pv.SettingsRecord.decode(bytes.fromhex(lt[n][5]), 1).epoch
                  for n in range(1, 15)]
        self.assertEqual(epochs, [0, 0, 0, 0, 1, 1, 2, 3, 4, 4, 5, 6, 7, 7])
        # R54: a non-bumping sample after B(15) was crossed latched nothing;
        # the covering update latched tick 15 with the later value.
        rec15 = pv.SettingsRecord.decode(bytes.fromhex(lt[15][5]), 1)
        self.assertEqual((lt[15][3], rec15.dev_norm, rec15.epoch),
                         ("update", 60, 7))
        sample = [e for e in v["events"] if e["op"] == "dev_norm"][-1]
        self.assertGreater(lt[15][2], sample["at"])
        self.assertEqual(lt[12][4] & 0x04, 0x04)
        self.assertEqual(lt[13][4] & 0x04, 0)

    def test_calibration_age_and_counter(self):
        v, lt = self.latched("calibration-age-and-counter")
        recs = {n: pv.SettingsRecord.decode(bytes.fromhex(x[5]), 1)
                for n, x in lt.items()}
        self.assertEqual(recs[1].cal_age, 0xFFFF)
        self.assertEqual(recs[13].cal_age, 5)
        st = frames_of(v, pv.KIND_STATEMENT)
        a = pv.PlainStatement.decode(pv.join_object(st[:20])[3])
        b = pv.PlainStatement.decode(pv.join_object(st[20:])[3])
        self.assertEqual((a.manifest.statement_counter,
                          b.manifest.statement_counter), (1, 3))


class TestScheduleClaims(unittest.TestCase):
    def test_fec_case23(self):
        sch = load("schedules.json")
        for case in sch["fec"]["cases"]:
            pages = case["pages"]
            for m, c in enumerate(pages):
                g, s = divmod(m, 5)
                common = g % 13 == 12
                if s in (0, 1):
                    self.assertEqual(c, "G")
                elif s == 2:
                    self.assertEqual(c, "E")
                elif s == 4:
                    self.assertEqual(c, "B" if common else "S")
                else:
                    self.assertIn(c, "A" if common else "CPE")
            e = [m for m, c in enumerate(pages) if c == "E"]
            self.assertEqual(max(b - a for a, b in zip(e, e[1:])), 5)
            self.assertEqual(case["longest_gap_s"], 1.25)

    def test_power_c1_c2(self):
        p = load("schedules.json")["power"]["pages"]
        prov = [i for i, c in enumerate(p) if c == "P"]
        self.assertTrue(all(b - a >= 4 for a, b in zip(prov, prov[1:])))
        self.assertFalse([i for i in prov if i % 121 in (117, 118, 0, 1)])
        self.assertEqual(sum(1 for c in p[:121] if c == "P"), 29)
        for i in range(len(p) - 3):
            self.assertGreaterEqual(p[i:i + 4].count("T"), 2)


if __name__ == "__main__":
    unittest.main()
