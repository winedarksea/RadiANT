#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Frozen-vector tests for provenance vector set 2 (package 4b-verifier).

    python -m unittest tools.test_provenance_set2   (from the repo root)

1. The set is FROZEN: every file listed in tools/vectors/provenance/set2/
   FROZEN still has the SHA-256 recorded there, and the generator
   reproduces the files byte for byte (`--check`).
2. The verifier still produces every vector's expected output, replayed
   from the JSON on disk (not regenerated).
3. What the vectors claim is checked from their bytes with the codec
   alone: a verified candidate's tag recomputes, no candidate of a failed
   page does, no page costs more than C = 8 evaluations, only failed pages
   are charged, and every session's verified checkpoints recompute under
   the session keys derived from set 1's published keys.
"""

from __future__ import annotations

import json
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_verifier as ver  # noqa: E402
import gen_provenance_set2 as gen  # noqa: E402
import gen_provenance_vectors as g1  # noqa: E402


def load(name):
    with open(os.path.join(gen.OUT_DIR, name), "rb") as f:
        return json.loads(f.read().decode("utf-8"))


class TestFrozen(unittest.TestCase):
    def test_files_match_frozen_digests(self):
        frozen = gen.frozen_digests()
        self.assertEqual(set(frozen), set(gen.FILES) | {"README.md"})
        for name, h in frozen.items():
            text = gen.read_text(os.path.join(gen.OUT_DIR, name))
            self.assertEqual(gen.digest(text), h, name + " changed; a "
                             "frozen vector needs the owner")

    def test_generator_reproduces_the_set(self):
        self.assertEqual(gen.main(["--check"]), 0)

    def test_capture_reproduces_the_frozen_inputs(self):
        """R142: the capture recipe, pinned to the pre-R131 transport,
        records the stored session inputs again (about 3 s)."""
        self.assertEqual(gen.main(["--capture", "--check"]), 0)

    def test_every_vector_names_its_set_and_policy(self):
        for name in gen.FILES:
            doc = load(name)
            self.assertEqual(doc["set"], gen.SET)
            for v in doc.get("cases", []) + doc.get("sessions", []):
                if name == "mapping.json":
                    self.assertIn("drift_ppm", v)
                else:
                    ver.VerifierPolicy.from_obj(v["policy"])
                self.assertTrue(v["covers"])


class TestReplay(unittest.TestCase):
    def test_unit_cases(self):
        for name in ("candidates.json", "notices.json"):
            for c in load(name)["cases"]:
                with self.subTest(case=c["name"]):
                    self.assertEqual(gen.run_case(c), c["expect"])

    def test_mapping_cases(self):
        for c in load("mapping.json")["cases"]:
            with self.subTest(case=c["name"]):
                m = ver.TimeMapping(c["drift_ppm"])
                got = []
                for op in c["ops"]:
                    if op[0] == "lower":
                        got.append(m.add_lower(op[1], op[2]))
                    elif op[0] == "upper":
                        got.append(m.add_upper(op[1], op[2]))
                    else:
                        got.append([m.lo(op[1]), m.hi(op[1]), m.d_hi(op[1]),
                                    m.d_lo(op[1]), m.empty])
                self.assertEqual(got, c["expect"])

    def test_sessions(self):
        for v in load("sessions.json")["sessions"]:
            with self.subTest(session=v["name"]):
                got = gen.replay(v)
                self.assertEqual(got["outcomes"], v["expect"]["outcomes"])
                self.assertEqual(got["summary"], v["expect"]["summary"])


def case(name):
    for f in ("candidates.json", "notices.json"):
        for c in load(f)["cases"]:
            if c["name"] == name:
                return c
    raise KeyError(name)


class TestHandWritten(unittest.TestCase):
    """Conformance M2: six frozen cases checked against literals worked out
    by hand from section 12.2.1, not from the generator."""

    def test_eight_evaluations_in_order(self):
        o = case("eight-evaluations-in-order")["expect"]["outcomes"][0]
        a1, a2 = 50_100, 50_100 + 65_536
        self.assertEqual((o["result"], o["evaluations"], o["charged"]),
                         ("failed", 8, True))
        self.assertEqual(o["tried"], [
            [1, 1016, 4, a1], [1, 1016, 4, a2], [1, 1016, 6, a1],
            [1, 1016, 6, a2], [2, 1008, 4, a1], [2, 1008, 4, a2],
            [2, 1008, 6, a1], [2, 1008, 6, a2]])

    def test_64_s_gap_1100_w_wrap(self):
        o = case("64-s-gap-1100-w-wrap")["expect"]["outcomes"][0]
        self.assertEqual((o["result"], o["evaluations"]), ("verified", 2))
        self.assertEqual(o["tried"], [[1, 1032, 4, 54_864],
                                      [1, 1032, 4, 120_400]])

    def test_two_wraps_88_s(self):
        c = case("two-wraps-88-s")["expect"]
        self.assertEqual(c["outcomes"][0]["result"], "buffered")
        self.assertEqual(c["outcomes"][0]["evaluations"], 0)
        self.assertEqual(c["state"]["buffering"], "reanchor")
        self.assertTrue(c["state"]["wants"]["fetch"])
        self.assertEqual(c["state"]["f_used"], 0)

    def test_two_wraps_84_s_evaluated(self):
        o = case("two-wraps-84-s-evaluated")["expect"]["outcomes"][0]
        self.assertEqual((o["result"], o["evaluations"]), ("verified", 1))
        self.assertEqual(o["tried"], [[1, 1042, 4, 60_000]])

    def test_replay_one_index_wrap_later(self):
        o = case("replay-one-index-wrap-later")["expect"]["outcomes"][0]
        self.assertEqual((o["result"], o["evaluations"]), ("failed", 2))
        self.assertEqual(o["tried"], [[0, 1032, 4, 115_536],
                                      [0, 1032, 6, 115_536]])

    def test_first_checkpoint_at_start_notice_tick(self):
        c = case("first-checkpoint-at-start-notice-tick")["expect"]
        start, cp = c["outcomes"]
        self.assertEqual((start["kind"], start["result"]),
                         ("start", "verified"))
        self.assertEqual((cp["result"], cp["evaluations"], cp["tried"]),
                         ("verified", 1, [[3, 1016, 4, 54_000]]))
        self.assertEqual((c["state"]["b"], c["state"]["t_a"],
                          c["state"]["a_b"]), (1016, 1016, 54_000))


class TestKeys(unittest.TestCase):
    def test_every_key_set_2_relies_on_is_a_registered_development_key(
            self):
        import ant_provenance_devkeys as devkeys
        import ant_provenance_trust as trust
        self.assertIn("gen_provenance_set2", devkeys.GENERATORS)
        for v in load("sessions.json")["sessions"]:
            vk = pv.compressed_of(g1.vector_key(v["verifier_key"]))
            self.assertIn(vk, trust.DEVELOPMENT_KEYS)
            cert = pv.Certificate.decode(bytes.fromhex(v["certificate"]))
            self.assertIn(cert.public_key, trust.DEVELOPMENT_KEYS)
            opening = next(e for e in v["events"] if e["op"] == "opening")
            st = pv.OpeningStatement.decode(bytes.fromhex(opening["data"]))
            self.assertIn(st.device_eph_pub, trust.DEVELOPMENT_KEYS)


class TestClaims(unittest.TestCase):
    def test_unit_case_tags_from_the_codec(self):
        key = gen.K
        for name in ("candidates.json", "notices.json"):
            for c in load(name)["cases"]:
                pages = [p for _, _, p in c["pages"]]
                outs = [o for o in c["expect"]["outcomes"]
                        if o["kind"] == "checkpoint"]
                cps = [bytes.fromhex(p) for p in pages
                       if not bytes.fromhex(p)[1] & 0x80]
                for o in c["expect"]["outcomes"]:
                    self.assertLessEqual(o["evaluations"], 8)
                    self.assertEqual(o["charged"], o["result"] == "failed")
                for page, o in zip(cps, [o for o in outs
                                         if o["result"] not in
                                         ("duplicate",)]):
                    if o["result"] not in ("verified", "failed"):
                        continue
                    slot = (page[1] >> 6) & 1
                    hits = [t for t in o["tried"] if pv.ant_tag(
                        key, pv.CheckpointInput(slot, t[1], t[0], t[3],
                                                t[2])) == page[4:8]]
                    with self.subTest(case=c["name"]):
                        if o["result"] == "verified":
                            self.assertEqual(hits, [o["tried"][-1]])
                        else:
                            self.assertEqual(hits, [])

    def test_session_checkpoints_recompute_under_derived_keys(self):
        for v in load("sessions.json")["sessions"]:
            opening = next(e for e in v["events"] if e["op"] == "opening")
            st = pv.OpeningStatement.decode(bytes.fromhex(opening["data"]))
            cert = pv.Certificate.decode(bytes.fromhex(v["certificate"]))
            serving = pv.ChannelId.decode(bytes.fromhex(v["serving"]))
            vd = g1.vector_key(v["verifier_key"])
            tbs = st.tbs(cert.hash(), serving, pv.raw_of(vd),
                         bytes.fromhex(v["context_hash"]))
            keys = pv.derive_session_keys(
                pv.ecdh_verifier(vd, st.device_eph_pub),
                pv.statement_hash(tbs))
            received = {e["data"] for e in v["events"] if e["op"] == "page"}
            for tick, acc, epoch, code, _ in \
                    v["expect"]["summary"]["checkpoints"]:
                page = pv.checkpoint_page(keys.k_d2v, pv.CheckpointInput(
                    st.slot, tick, code, acc, epoch))
                with self.subTest(session=v["name"], tick=tick):
                    self.assertIn(page.hex(), received)

    def test_session_verdicts(self):
        s = {v["name"]: v["expect"]["summary"]
             for v in load("sessions.json")["sessions"]}
        for name, sm in s.items():
            with self.subTest(session=name):
                if name == "forged-flood-denied":
                    self.assertEqual(sm["f_used"], 16)
                    self.assertEqual(sm["verdicts"][0][1],
                                     ver.VERDICT_DENIED)
                elif name == "slow-clock-out-of-policy":
                    self.assertEqual(sm["verdicts"][0][1], ver.VERDICT_CLOCK)
                    self.assertEqual(sm["f_used"], 0)
                else:
                    self.assertEqual(sm["f_used"], 0)
                    self.assertEqual([v[1] for v in sm["verdicts"]],
                                     [ver.VERDICT_CLOSED])
                    self.assertTrue(sm["close_verified"])


if __name__ == "__main__":
    unittest.main()
