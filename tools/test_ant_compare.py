#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""tools/ant_compare.py with no radio: rig validation, the statistics, every
pre-registered verdict rule, and the summary built from canned child JSON.

The verdict rules are the part that must not drift. They were written down
before any data was taken, and a rule that quietly changed shape after the
first run would be the same act as moving a threshold to fit a result.
"""

from __future__ import annotations

import math
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])

import ant_compare as ac  # noqa: E402

RIG = Path(__file__).resolve().parent / "compare_rigs" / "2026-11-07-fixed.toml"


def minimal_raw(**round_overrides) -> dict:
    rnd = {"name": "A", "transmitters": ["TX"], "phases": ["loss"]}
    rnd.update(round_overrides)
    return {
        "meta": {"name": "t"},
        "device": [
            {"name": "Ref", "address": "usb:006", "stack": "reference"},
            {"name": "R1", "address": "usb:AAAA", "part": "nrf52840"},
            {"name": "TX", "address": "port:COM5", "part": "nrf5340net",
             "transmit": True, "device_number_base": 53000},
            {"name": "TX2", "address": "port:COM4", "part": "nrf54l15",
             "transmit": True, "device_number_base": 54000},
        ],
        "round": [rnd],
    }


class TestRigFile(unittest.TestCase):
    def test_the_shipped_rig_parses(self):
        rig = ac.load_rig(RIG)
        self.assertEqual(rig.reference.name, "Garmin")
        self.assertEqual([r.name for r in rig.rounds], ["A", "B", "C"])
        self.assertEqual(rig.round("C").repeats, {"multi": 2})
        # Round A: the idle 54L15 listens; the 5340 does not hear itself.
        names = [d.name for d in rig.receivers_for(rig.round("A"))]
        self.assertEqual(names[0], "Garmin", "the reference leads")
        self.assertIn("54L15", names)
        self.assertNotIn("5340", names)
        # Round C: both DKs transmit, so neither receives.
        names_c = [d.name for d in rig.receivers_for(rig.round("C"))]
        self.assertNotIn("5340", names_c)
        self.assertNotIn("54L15", names_c)

    def test_device_numbers_are_pinned_per_round_and_phase(self):
        rig = ac.load_rig(RIG)
        a = rig.device_number(rig.round("A"), "5340", "loss")
        b = rig.device_number(rig.round("B"), "54L15", "loss")
        self.assertTrue(53000 <= a < 54000)
        self.assertTrue(54000 <= b < 55000)
        self.assertNotEqual(rig.device_number(rig.round("A"), "5340", "loss"),
                            rig.device_number(rig.round("A"), "5340",
                                              "acquire"))

    def test_a_port_receivers_rig_baud_reaches_ant_verify(self):
        # 2026-12-12: the XIAO's 57600 wire was opened at run_targets()'s
        # one default 115200, and every loss window read "no startup message".
        import ant_multi_verify as mv
        raw = minimal_raw()
        raw["device"].append({"name": "UART", "address": "port:COM13",
                              "baud": 57600, "part": "nrf54lm20a"})
        rig = ac.parse_rig(raw)
        devs = [rig.devices["UART"], rig.devices["R1"]]
        cmds = [mv.child_command(t, 1.0, [1], [], Path("x.json"))
                for t in ac._targets(devs)]
        uart = cmds[0]
        self.assertEqual(uart[uart.index("--baud") + 1], "57600")
        self.assertNotIn("--baud", cmds[1])

    def test_overrides_are_typed(self):
        rig = ac.load_rig(RIG, ["phases.loss.seconds=30",
                                "phases.ladder.rungs=levels"])
        self.assertEqual(rig.phase("loss")["seconds"], 30)
        self.assertEqual(rig.phase("ladder")["rungs"], "levels")

    def test_exactly_one_reference(self):
        raw = minimal_raw()
        raw["device"][1]["stack"] = "reference"
        with self.assertRaisesRegex(ac.RigError, "exactly one"):
            ac.parse_rig(raw)
        raw = minimal_raw()
        raw["device"][0]["stack"] = "radiant"
        with self.assertRaisesRegex(ac.RigError, "exactly one"):
            ac.parse_rig(raw)

    def test_the_reference_cannot_transmit(self):
        raw = minimal_raw()
        raw["device"][0]["transmit"] = True
        with self.assertRaisesRegex(ac.RigError, "must not transmit"):
            ac.parse_rig(raw)

    def test_a_transmitter_must_be_marked_and_numbered(self):
        raw = minimal_raw(transmitters=["R1"])
        with self.assertRaisesRegex(ac.RigError, "transmit = true"):
            ac.parse_rig(raw)
        raw = minimal_raw()
        del raw["device"][2]["device_number_base"]
        with self.assertRaisesRegex(ac.RigError, "device_number_base"):
            ac.parse_rig(raw)

    def test_a_tool_default_device_number_is_refused(self):
        raw = minimal_raw()
        raw["device"][2]["device_number_base"] = 14871
        with self.assertRaisesRegex(ac.RigError, "tool default"):
            ac.parse_rig(raw)

    def test_two_transmitters_cannot_share_device_numbers(self):
        raw = minimal_raw(transmitters=["TX", "TX2"], phases=["multi"],
                          multi_split={p: "TX" for p in
                                       ac.DEFAULT_MULTI_PROFILES})
        raw["device"][3]["device_number_base"] = 53000
        with self.assertRaisesRegex(ac.RigError, "used by both"):
            ac.parse_rig(raw)

    def test_a_two_transmitter_multi_needs_a_split(self):
        raw = minimal_raw(transmitters=["TX", "TX2"], phases=["multi"])
        with self.assertRaisesRegex(ac.RigError, "multi_split"):
            ac.parse_rig(raw)

    def test_a_ladder_needs_one_transmitter_with_a_part(self):
        raw = minimal_raw(transmitters=["TX", "TX2"], phases=["ladder"])
        with self.assertRaisesRegex(ac.RigError, "exactly one transmitter"):
            ac.parse_rig(raw)
        raw = minimal_raw(phases=["ladder"])
        del raw["device"][2]["part"]
        with self.assertRaisesRegex(ac.RigError, "part"):
            ac.parse_rig(raw)

    def test_identity_and_usb_are_not_round_phases(self):
        with self.assertRaisesRegex(ac.RigError, "run once"):
            ac.parse_rig(minimal_raw(phases=["usb"]))

    def test_unknown_phase_keys_are_refused_not_ignored(self):
        raw = minimal_raw()
        raw["phases"] = {"loss": {"secnds": 30}}
        with self.assertRaisesRegex(ac.RigError, "unknown keys"):
            ac.parse_rig(raw)

    def test_bad_address_is_refused(self):
        raw = minimal_raw()
        raw["device"][1]["address"] = "COM9"
        with self.assertRaises(ac.RigError):
            ac.parse_rig(raw)

    def test_explicit_receivers_must_include_the_reference(self):
        with self.assertRaisesRegex(ac.RigError, "reference"):
            ac.parse_rig(minimal_raw(receivers=["R1"]))


class TestStatistics(unittest.TestCase):
    def test_wilson_matches_a_known_interval(self):
        # 10/100: Wilson 95 % is 5.52 % .. 17.44 % (standard table value).
        p, lo, hi = ac.wilson(10, 100)
        self.assertAlmostEqual(p, 10.0)
        self.assertAlmostEqual(lo, 5.52, places=2)
        self.assertAlmostEqual(hi, 17.44, places=2)

    def test_wilson_at_zero_has_a_real_upper_bound(self):
        # The normal approximation would give [0, 0] here and claim
        # certainty from 1200 packets.
        p, lo, hi = ac.wilson(0, 1200)
        self.assertEqual(p, 0.0)
        self.assertEqual(lo, 0.0)
        self.assertGreater(hi, 0.2)
        self.assertLess(hi, 0.4)

    def test_wilson_refuses_nonsense(self):
        self.assertIsNone(ac.wilson(0, 0))
        with self.assertRaises(ValueError):
            ac.wilson(5, 4)

    def test_quantile_tolerates_censored_misses(self):
        self.assertEqual(ac.quantile([1.0, 2.0, 3.0], 0.5), 2.0)
        self.assertEqual(ac.quantile([1.0, math.inf, math.inf], 0.5),
                         math.inf)
        self.assertEqual(ac.quantile([1.0, 2.0, math.inf], 0.5), 2.0)
        self.assertIsNone(ac.quantile([], 0.5))


class TestVerdictRules(unittest.TestCase):
    def test_loss_better(self):
        v, _ = ac.verdict_rate((2, 1200), (60, 1200))
        self.assertEqual(v, ac.BETTER)

    def test_loss_equal(self):
        v, _ = ac.verdict_rate((2, 1200), (2, 1200))
        self.assertEqual(v, ac.EQUAL)
        # Pooled L1+L2 at the ~1 % floor clears the margin.
        self.assertEqual(ac.verdict_rate((24, 2400), (24, 2400))[0], ac.EQUAL)

    def test_identical_receivers_on_too_few_packets_are_not_called_equal(self):
        # The rule's power limit, pinned so nobody "fixes" it by loosening:
        # at 1 % loss one 300 s window (1200 packets) gives a Wilson upper
        # bound of ~1.74 %, past the 1.5 % non-inferiority line, so two
        # identical receivers are Inconclusive until more windows pool. At
        # the room's 5-8 % it takes far more packets still.
        self.assertEqual(ac.verdict_rate((12, 1200), (12, 1200))[0],
                         ac.INCONCLUSIVE)
        self.assertEqual(ac.verdict_rate((144, 2400), (144, 2400))[0],
                         ac.INCONCLUSIVE)

    def test_loss_worse(self):
        v, _ = ac.verdict_rate((80, 1200), (6, 1200))
        self.assertEqual(v, ac.WORSE)

    def test_loss_straddling_the_margin_is_inconclusive(self):
        # 1.0 % vs 0.5 % on 1200: the receiver's interval runs from below the
        # 1.0 pp line to above it - neither shown equal nor shown worse.
        v, detail = ac.verdict_rate((12, 1200), (6, 1200))
        self.assertEqual(v, ac.INCONCLUSIVE)
        self.assertIn("straddles", detail)

    def test_loss_missing_is_inconclusive(self):
        self.assertEqual(ac.verdict_rate(None, (6, 1200))[0], ac.INCONCLUSIVE)
        self.assertEqual(ac.verdict_rate((6, 1200), None)[0], ac.INCONCLUSIVE)

    def test_acquire_rules(self):
        ref = [2.0] * 20
        self.assertEqual(ac.verdict_acquire([2.1] * 20, ref)[0], ac.EQUAL)
        self.assertEqual(ac.verdict_acquire([0.5] * 20, ref)[0], ac.BETTER)
        self.assertEqual(ac.verdict_acquire([3.0] * 20, ref)[0], ac.WORSE)
        # Lower median but overlapping IQRs is only Equal, not Better.
        spread_rx = [0.5, 1.0, 1.5, 1.9, 2.5, 3.0] * 3
        spread_ref = [1.0, 1.5, 2.0, 2.5, 3.0, 3.5] * 3
        self.assertEqual(ac.verdict_acquire(spread_rx, spread_ref)[0],
                         ac.EQUAL)

    def test_acquire_with_too_many_misses_is_inconclusive(self):
        v, detail = ac.verdict_acquire([None] * 15 + [1.0] * 5, [2.0] * 20)
        self.assertEqual(v, ac.INCONCLUSIVE)
        self.assertIn("5 of 20 cycles; the rule needs at least 10", detail)
        self.assertEqual(ac.verdict_acquire(None, [2.0] * 20)[0],
                         ac.INCONCLUSIVE)

    def test_misses_count_against_the_median_rather_than_vanishing(self):
        # 8 misses of 20 drags the median up; dropping them would read 1.0 s.
        rx = [None] * 8 + [1.0] * 12
        stats = ac.acquire_stats(rx)
        self.assertEqual(stats["misses"], 8)
        self.assertEqual(stats["q3"], math.inf)

    def test_knee_rules(self):
        ref = {"knee_dbm": -20.0, "dial_trustworthy": True}
        self.assertEqual(ac.verdict_knee({"knee_dbm": -20.8,
                                          "dial_trustworthy": True}, ref)[0],
                         ac.EQUAL)
        self.assertEqual(ac.verdict_knee({"knee_dbm": -22.0,
                                          "dial_trustworthy": True}, ref)[0],
                         ac.BETTER)
        self.assertEqual(ac.verdict_knee({"knee_dbm": -18.5,
                                          "dial_trustworthy": True}, ref)[0],
                         ac.WORSE)

    def test_knee_without_a_trustworthy_dial_or_knee_is_inconclusive(self):
        ref = {"knee_dbm": -20.0, "dial_trustworthy": True}
        self.assertEqual(ac.verdict_knee({"knee_dbm": -25.0,
                                          "dial_trustworthy": False}, ref)[0],
                         ac.INCONCLUSIVE)
        v, detail = ac.verdict_knee({"knee_dbm": None,
                                     "dial_trustworthy": True,
                                     "reason": "below the bottom"}, ref)
        self.assertEqual(v, ac.INCONCLUSIVE)
        self.assertIn("never reached", detail)

    def test_a_receiver_without_rssi_inherits_the_ladder_dial(self):
        no_rssi = {"slope": None, "reason": "fewer than three rungs"}
        results = {
            "Garmin": {"knee_dbm": -20.0, "dial_trustworthy": False,
                       "rssi_slope": no_rssi},
            "Feather": {"knee_dbm": -20.5, "dial_trustworthy": True,
                        "rssi_slope": {"slope": 1.02}},
        }
        eff = ac.effective_dial(results)
        self.assertTrue(eff["Garmin"]["dial_trustworthy"])
        self.assertEqual(ac.verdict_knee(eff["Feather"], eff["Garmin"])[0],
                         ac.EQUAL)
        # A failed fit anywhere fails the inherited verdict too.
        results["Feather"]["dial_trustworthy"] = False
        eff = ac.effective_dial(results)
        self.assertFalse(eff["Garmin"]["dial_trustworthy"])
        # Nobody reporting RSSI: nothing to inherit, stays failed.
        only = {"Garmin": dict(results["Garmin"])}
        self.assertFalse(ac.effective_dial(only)["Garmin"]["dial_trustworthy"])

    def test_usb_rules(self):
        ref = {"p50": 1.0, "p99": 2.0}
        self.assertEqual(ac.verdict_usb({"p50": 1.05, "p99": 2.5}, ref)[0],
                         ac.EQUAL)
        self.assertEqual(ac.verdict_usb({"p50": 0.9, "p99": 1.5}, ref)[0],
                         ac.BETTER)
        # Lower median alone, with a worse tail, is Equal - not Better.
        self.assertEqual(ac.verdict_usb({"p50": 0.9, "p99": 3.0}, ref)[0],
                         ac.EQUAL)
        self.assertEqual(ac.verdict_usb({"p50": 1.2, "p99": 1.5}, ref)[0],
                         ac.WORSE)
        self.assertEqual(ac.verdict_usb(None, ref)[0], ac.INCONCLUSIVE)


def verify_json(missed: int, sent: int, dn: int, unaccounted: int = 0,
                channels: int = 1, exact: bool = True,
                exact_scope: str | None = None) -> dict:
    """A canned ant_verify --json document, cut down to what is read."""
    per, chans, idents = {}, [], {}
    for ch in range(channels):
        per[str(ch)] = {
            "channel": ch, "profile": "power" if ch == 0 else "heart-rate",
            "device_number": dn + ch, "packets": sent - missed,
            "exact_missed": missed if exact else None,
            "exact_sent": sent if exact else None,
        }
        if exact and exact_scope is not None:
            per[str(ch)]["exact_scope"] = exact_scope
        chans.append({"channel": ch, "expected_packets": float(sent)})
        idents[str(ch)] = {"device_number": dn + ch, "device_type": 11}
    return {"derived": {"per_channel": per, "rssi_dbm_mean": -50.0},
            "channels": chans, "identities": idents,
            "accounting": {"unaccounted": unaccounted}, "pass": True}


def window(phase: str, rep: int, per_rx: dict[str, tuple[int, int]],
           warnings=None, exact_scope: str | None = None) -> dict:
    results = {rx: {"counts": ac.verify_counts(
                   verify_json(m, s, 53000, exact_scope=exact_scope))}
               for rx, (m, s) in per_rx.items()}
    return {"phase": phase, "round": "A", "rep": rep, "results": results,
            "warnings": warnings or []}


class TestChildJson(unittest.TestCase):
    def test_exact_counts_are_read(self):
        c = ac.verify_counts(verify_json(3, 1200, 53000))
        self.assertEqual((c["missed"], c["sent"], c["basis"]),
                         (3, 1200, "exact"))

    def test_wall_clock_is_the_labelled_fallback(self):
        c = ac.verify_counts(verify_json(3, 1200, 53000, exact=False))
        self.assertEqual(c["basis"], "wall_clock")
        self.assertEqual(c["missed"], 3)

    def test_an_upper_bound_scope_is_labelled_not_exact(self):
        # ant_verify scopes 0x60's figure "slot (upper bound)" when a
        # host-driven master's refill counted a slot never sent.
        c = ac.verify_counts(verify_json(3, 1200, 53000,
                                         exact_scope="slot (upper bound)"))
        self.assertEqual(c["basis"], "exact_upper_bound")
        self.assertEqual(c["per_channel"]["0"]["basis"], "exact_upper_bound")
        plain = ac.verify_counts(verify_json(3, 1200, 53000,
                                             exact_scope="slot"))
        self.assertEqual(plain["basis"], "exact")

    def test_multi_channel_pools_as_one_ratio(self):
        c = ac.verify_counts(verify_json(6, 1200, 53000, channels=4))
        self.assertEqual((c["missed"], c["sent"]), (24, 4800))
        self.assertEqual(len(c["per_channel"]), 4)

    def test_no_json_counts_nothing(self):
        self.assertIsNone(ac.verify_counts(None)["sent"])

    def test_window_sanity_flags_each_trap(self):
        good = verify_json(0, 1200, 53000)
        self.assertEqual(ac.window_sanity(good, [53000], 300, 301), [])
        self.assertTrue(any("unaccounted" in p for p in ac.window_sanity(
            verify_json(0, 1200, 53000, unaccounted=4), [53000], 300, 301)))
        self.assertTrue(any("pinned" in p for p in ac.window_sanity(
            good, [53999], 300, 301)))
        self.assertTrue(any("dropped port" in p for p in ac.window_sanity(
            good, [53000], 300, 120)))
        self.assertEqual(ac.window_sanity(None, [53000], 300, 1),
                         ["no JSON written"])

    def test_collisions_in_an_old_document_are_not_host_loss(self):
        # Written before ant_verify counted CHANNEL_COLLISION: its
        # `unaccounted` includes them, and the sanity check takes them back.
        doc = verify_json(0, 1200, 53000, unaccounted=155)
        doc["events"] = {"EVENT_RX_FAIL": 11, "EVENT_CHANNEL_COLLISION": 156}
        self.assertEqual(ac.window_sanity(doc, [53000], 300, 301), [])
        doc["events"]["EVENT_CHANNEL_COLLISION"] = 150
        self.assertTrue(any("unaccounted=5" in p for p in ac.window_sanity(
            doc, [53000], 300, 301)))

    def test_a_new_document_is_taken_at_its_word(self):
        doc = verify_json(0, 1200, 53000, unaccounted=7)
        doc["accounting"]["collisions"] = 156
        doc["events"] = {"EVENT_CHANNEL_COLLISION": 156}
        self.assertTrue(any("unaccounted=7" in p for p in ac.window_sanity(
            doc, [53000], 300, 301)))

    def test_report_only_rejudges_stored_windows(self):
        import json
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            doc = verify_json(0, 1200, 53000, unaccounted=155)
            doc["events"] = {"EVENT_CHANNEL_COLLISION": 156}
            (out / "w.json").write_text(json.dumps(doc), encoding="utf-8")
            rec = {"phase": "multi", "round": "A", "rep": 1, "seconds": 300,
                   "device_numbers": [53000],
                   "warnings": ["Garmin: unaccounted=155 (loss after the "
                                "radio)", "5340: ant_sim rc 1"],
                   "results": {"Garmin": {
                       "json": "w.json", "wall_s": 301,
                       "problems": ["unaccounted=155 (loss after the radio)"]},
                       "Feather": {"json": "missing.json", "wall_s": 3,
                                   "problems": ["boom", "no JSON written"]}}}
            self.assertEqual(ac.resanitize([rec], out), 1)
            self.assertEqual(rec["results"]["Garmin"]["problems"], [])
            # The transmitter's warning stays; a window with no JSON keeps
            # what was recorded, error text included.
            self.assertEqual(rec["warnings"], ["5340: ant_sim rc 1"])
            self.assertEqual(rec["results"]["Feather"]["problems"],
                             ["boom", "no JSON written"])

    def test_probe_and_sim_logs(self):
        probe = ("  OK: 'RADIANT0.01B00'\n      max channels: 32, max "
                 "networks: 3\nPASS: reset -> startup")
        p = ac.parse_probe_log(probe)
        self.assertEqual((p["version"], p["channels"], p["networks"]),
                         ("RADIANT0.01B00", 32, 3))
        sim = ("  OK: channel 0 - bicycle power, device #53000 type 0x0B\n"
               "    12 sent on the wall-clock fallback\n")
        s = ac.parse_sim_log(sim)
        self.assertEqual(s["fallbacks"], 12)
        self.assertEqual(s["device_numbers"], [53000])
        self.assertFalse(s["paced"])


class TestSummary(unittest.TestCase):
    def setUp(self):
        self.rig = ac.load_rig(RIG)

    def test_loss_verdicts_from_two_windows(self):
        records = [
            window("loss", 1, {"Garmin": (12, 1200), "Feather": (2, 1200),
                               "Dongle": (12, 1200), "54L15": (80, 1200)}),
            window("loss", 2, {"Garmin": (14, 1200), "Feather": (3, 1200),
                               "Dongle": (11, 1200), "54L15": (85, 1200)}),
        ]
        s = ac.build_summary(self.rig, records)
        got = {v["receiver"]: v["verdict"] for v in s["verdicts"]
               if v["metric"] == "loss"}
        self.assertEqual(got["Feather"], ac.BETTER)
        self.assertEqual(got["Dongle"], ac.EQUAL)
        self.assertEqual(got["54L15"], ac.WORSE)
        self.assertNotIn("Garmin", got, "the reference is not judged")

    def test_a_gap_that_does_not_repeat_is_inconclusive(self):
        records = [
            window("loss", 1, {"Garmin": (12, 1200), "Feather": (2, 1200)}),
            window("loss", 2, {"Garmin": (12, 1200), "Feather": (60, 1200)}),
        ]
        s = ac.build_summary(self.rig, records)
        v = next(v for v in s["verdicts"] if v["receiver"] == "Feather")
        self.assertEqual(v["verdict"], ac.INCONCLUSIVE)
        self.assertIn("does not repeat", v["detail"])
        self.assertGreater(v["gap_spread_pp"], 1.0)

    def test_a_window_the_reference_missed_is_dropped_for_both(self):
        records = [
            window("loss", 1, {"Garmin": (30, 1200), "Feather": (2, 1200)}),
            window("loss", 2, {"Feather": (900, 1200)}),
        ]
        s = ac.build_summary(self.rig, records)
        v = next(v for v in s["verdicts"] if v["receiver"] == "Feather")
        self.assertEqual(v["windows"], 1)
        self.assertEqual(v["verdict"], ac.BETTER)

    def test_missing_receiver_is_inconclusive(self):
        records = [window("loss", 1, {"Garmin": (12, 1200)})]
        s = ac.build_summary(self.rig, records)
        got = {v["receiver"]: v["verdict"] for v in s["verdicts"]}
        self.assertEqual(got["Feather"], ac.INCONCLUSIVE)

    def test_every_phase_lands_in_the_summary_and_markdown(self):
        cycles = [{"Garmin": 2.0, "Feather": 1.0, "Dongle": None,
                   "54L15": 2.1} for _ in range(20)]
        records = [
            window("loss", 1, {"Garmin": (6, 1200), "Feather": (6, 1200)}),
            window("multi", 1, {"Garmin": (6, 1200), "Feather": (6, 1200)}),
            {"phase": "acquire", "round": "A", "rep": 1, "cycles": cycles,
             "warnings": []},
            {"phase": "ladder", "round": "A", "rep": 1, "warnings": [],
             "results": {"Garmin": {"knee_dbm": -20.0,
                                    "dial_trustworthy": True},
                         "Feather": {"knee_dbm": -22.5,
                                     "dial_trustworthy": True}}},
            {"phase": "acked", "round": "A", "rep": 1, "warnings": [],
             "blocks": [{"receiver": "Garmin", "sent": 60, "completed": 59,
                         "failed": 1, "peer_received": 59},
                        {"receiver": "Feather", "sent": 60, "completed": 60,
                         "failed": 0, "peer_received": 60}]},
            {"phase": "usb", "round": "-", "rep": 0, "warnings": [],
             "results": {"Garmin": {"p50": 1.0, "p99": 2.0},
                         "Feather": {"p50": 0.5, "p99": 1.0}}},
        ]
        s = ac.build_summary(self.rig, records)
        metrics = {(v["metric"], v["receiver"]): v["verdict"]
                   for v in s["verdicts"]}
        self.assertEqual(metrics[("acquire", "Feather")], ac.BETTER)
        self.assertEqual(metrics[("acquire", "Dongle")], ac.INCONCLUSIVE)
        self.assertEqual(metrics[("ladder", "Feather")], ac.BETTER)
        self.assertEqual(metrics[("ladder", "Dongle")], ac.INCONCLUSIVE)
        self.assertIn(("acked", "Feather"), metrics)
        self.assertEqual(metrics[("usb", "Feather")], ac.BETTER)
        self.assertIn(("loss (multi, pooled)", "Feather"), metrics)

        md = ac.render_markdown(self.rig, s, records)
        for heading in ("## Verdicts", "### acquisition", "### sensitivity",
                        "### acknowledged", "## USB round trip",
                        "## Decision rules", "## Caveats",
                        "multi, loss % per profile"):
            self.assertIn(heading, md)
        self.assertIn("0 dBm at most", md, "5340 ceiling caveat")
        self.assertIn("UART", md)

    def test_an_upper_bound_window_marks_the_multi_table_and_caveats(self):
        records = [
            window("multi", 1, {"Garmin": (12, 1200), "Feather": (2, 1200)}),
            window("multi", 2, {"Garmin": (14, 1200), "Feather": (3, 1200)},
                   exact_scope="slot (upper bound)"),
        ]
        s = ac.build_summary(self.rig, records)
        per = s["rounds"][0]["metrics"]["multi per profile"]
        # One upper-bound window makes the pooled figure an upper bound.
        self.assertEqual(per["Feather"]["power"]["basis"],
                         "exact_upper_bound")
        md = ac.render_markdown(self.rig, s, records)
        self.assertIn("`ub` = exact counter, upper bound", md)
        self.assertRegex(md, r"\| Feather \| [0-9.]+ ub")
        self.assertTrue(any("upper bound" in c
                            for c in ac.caveats(self.rig, records)))
        exact_only = records[:1]
        self.assertFalse(any("upper bound" in c
                             for c in ac.caveats(self.rig, exact_only)))

    def test_records_upsert_by_key_and_survive_a_rerun(self):
        a = window("loss", 1, {"Garmin": (6, 1200)})
        b = window("loss", 1, {"Garmin": (9, 1200)})
        c = window("loss", 2, {"Garmin": (9, 1200)})
        records = ac.upsert(ac.upsert(ac.upsert([], a), c), b)
        self.assertEqual(len(records), 2)
        self.assertIs(records[-1], b)
        with tempfile.TemporaryDirectory() as tmp:
            ac.save(self.rig, Path(tmp), records)
            self.assertEqual(len(ac.load_records(Path(tmp))), 2)
            self.assertTrue((Path(tmp) / "summary.md").exists())

    def test_sim_plan_splits_and_numbers_like_ant_sim(self):
        rnd = self.rig.round("C")
        per_tx, numbers = ac._sim_plan(self.rig, rnd, "multi",
                                       list(ac.DEFAULT_MULTI_PROFILES))
        self.assertEqual(per_tx, {"5340": ["power", "heart-rate"],
                                  "54L15": ["csc", "fec-treadmill"]})
        base53 = self.rig.device_number(rnd, "5340", "multi")
        base54 = self.rig.device_number(rnd, "54L15", "multi")
        self.assertEqual(numbers, [base53, base53 + 1, base54, base54 + 1])


MARKETING = RIG.parent / "2026-12-06-marketing.toml"


def ramp_window(count: int, per_rx: dict, rnd: str = "C") -> dict:
    """A ramp record: per_rx maps a receiver to (missed, sent) or to
    ("limited", channels)."""
    results = {}
    for rx, value in per_rx.items():
        if value[0] == "limited":
            results[rx] = {"capacity_limited": True, "channels": value[1]}
        else:
            results[rx] = {"counts": ac.verify_counts(
                verify_json(value[0], value[1], 53250, channels=1))}
    return {"phase": "ramp", "round": rnd, "rep": count, "count": count,
            "device_numbers": list(range(53250, 53250 + count)),
            "results": results, "warnings": []}


class TestCompare3Rig(unittest.TestCase):
    def setUp(self):
        self.rig = ac.load_rig(MARKETING)

    def test_the_marketing_rig_parses_and_splits_evenly(self):
        self.assertEqual(self.rig.reference.name, "Garmin")
        sensors = self.rig.phase("ramp")["sensors"]
        four = ac.ramp_selection(sensors, ["5340", "54L15"], 4)
        # Exactly 11-14's round C multi set and split.
        self.assertEqual(sorted(four), sorted([
            ("power", "5340"), ("heart-rate", "5340"),
            ("csc", "54L15"), ("fec-treadmill", "54L15")]))
        sixteen = ac.ramp_selection(sensors, ["5340", "54L15"], 16)
        self.assertEqual(sum(1 for _, t in sixteen if t == "5340"), 8)
        # Smaller counts are prefixes of the larger.
        self.assertEqual(sixteen[:4], four)
        self.assertTrue(any("54100" in w for w in self.rig.warnings))
        self.assertEqual(
            [d.name for d in ac.acked_receivers(self.rig,
                                                self.rig.round("B"))],
            ["Garmin", "ProMicro", "Dongle"])
        # The loss window of the same round still hears on the idle DK.
        self.assertIn("5340", [d.name for d in
                               self.rig.receivers_for(self.rig.round("B"))])

    def test_duplicate_profiles_are_numbered_by_position(self):
        rnd = self.rig.round("C")
        per_tx, numbers = ac._sim_plan(
            self.rig, rnd, "ramp", ["power", "csc", "power", "power"],
            ["5340", "54L15", "5340", "54L15"])
        b53 = self.rig.device_number(rnd, "5340", "ramp")
        b54 = self.rig.device_number(rnd, "54L15", "ramp")
        self.assertEqual(per_tx, {"5340": ["power", "power"],
                                  "54L15": ["csc", "power"]})
        self.assertEqual(numbers, [b53, b54, b53 + 1, b54 + 1])
        self.assertEqual(len(set(numbers)), 4)

    def test_ramp_refusals(self):
        with self.assertRaisesRegex(ValueError, "only 2 sensors"):
            ac.ramp_selection([{"profile": "power", "transmitter": "TX"},
                               {"profile": "csc", "transmitter": "TX"}],
                              ["TX"], 3)
        with self.assertRaisesRegex(ValueError, "unknown profile"):
            ac.ramp_selection([{"profile": "warp", "transmitter": "TX"}],
                              ["TX"], 1)
        raw = minimal_raw(phases=["ramp"])
        raw["phases"] = {"ramp": {"counts": [9], "sensors": [
            {"profile": "power", "transmitter": "TX"}] * 9}}
        with self.assertRaisesRegex(ac.RigError, "at most 8"):
            ac.parse_rig(raw)

    def test_a_receiver_beyond_its_channels_is_capacity_limited(self):
        receivers = self.rig.receivers_for(self.rig.round("C"))
        identity = {"Garmin": {"channels": 8}, "ProMicro": {"channels": 32}}
        launch, limited = ac.ramp_launch(receivers, identity, 16)
        self.assertEqual(limited, {"Garmin": {"capacity_limited": True,
                                              "channels": 8}})
        # Dongle has no identity figure: launched, never guessed out.
        self.assertEqual([d.name for d in launch], ["ProMicro", "Dongle"])
        launch8, limited8 = ac.ramp_launch(receivers, identity, 8)
        self.assertEqual(limited8, {})
        self.assertEqual(len(launch8), 3)

    def test_ramp_summary_judges_only_where_the_reference_has_a_figure(self):
        records = [
            ramp_window(8, {"Garmin": (40, 1000), "ProMicro": (5, 1000)}),
            ramp_window(16, {"Garmin": ("limited", 8),
                             "ProMicro": (9, 1000)}),
        ]
        s = ac.build_summary(self.rig, records)
        metrics = {v["metric"] for v in s["verdicts"]}
        self.assertIn("loss (ramp 8)", metrics)
        self.assertNotIn("loss (ramp 16)", metrics)
        ramp = s["rounds"][0]["metrics"]["ramp"]
        self.assertTrue(ramp["16"]["Garmin"]["capacity_limited"])
        self.assertAlmostEqual(ramp["16"]["ProMicro"]["loss_pct"], 0.9)
        md = ac.render_markdown(self.rig, s, records)
        self.assertIn("not supported (8-channel limit)", md)
        rows = {r["count"]: r for r in s["loss_vs_count"]["Garmin"]}
        self.assertTrue(rows[16]["capacity_limited"])
        self.assertEqual(rows[8]["sent"], 1000)

    def test_precheck_rung_and_decision(self):
        rungs = [0, -1, -2, -3, -4, -5, -6, -7, -8, -12, -16, -20, -40]
        self.assertEqual(ac.precheck_top(rungs, -40), -20)
        with self.assertRaises(ac.RigError):
            ac.precheck_top(rungs, -30)
        with self.assertRaises(ac.RigError):
            ac.precheck_top(rungs, 0)

        def res(loss):
            return {"steps": [{"tx_power_dbm": -20, "loss_pct": 0.0},
                              {"tx_power_dbm": -40, "loss_pct": loss}]}
        run, why = ac.precheck_decision({"Garmin": res(1.0),
                                         "ProMicro": res(0.5)}, -40, 5.0)
        self.assertFalse(run)
        self.assertIn("knee unreachable at this placement", why)
        run, _ = ac.precheck_decision({"Garmin": res(1.0),
                                       "Dongle": res(7.5)}, -40, 5.0)
        self.assertTrue(run)
        run, why = ac.precheck_decision({}, -40, 5.0)
        self.assertFalse(run)
        self.assertIn("no loss figure", why)

    def test_a_skipped_ladder_gives_no_verdicts_and_says_why(self):
        rec = {"phase": "ladder", "round": "A", "rep": 1, "results": {},
               "warnings": [], "skipped": "knee unreachable at this "
               "placement: ...", "precheck": {
                   "dbm": -40, "top_dbm": -20, "run_full": False,
                   "detail": "knee unreachable at this placement: ..."}}
        s = ac.build_summary(self.rig, [rec])
        self.assertFalse([v for v in s["verdicts"] if v["metric"] == "ladder"])
        self.assertTrue(any("ladder skipped" in w
                            for w in s["rounds"][0]["warnings"]))
        self.assertIn("**Ladder precheck**",
                      ac.render_markdown(self.rig, s, [rec]))

    def test_identity_resets_every_device_after_ant_features(self):
        with tempfile.TemporaryDirectory() as tmp:
            bench = ac.Bench(self.rig, Path(tmp), dry_run=True)
            calls = []
            # bench.py() builds [python, -u, tool, args...]
            bench.run = lambda cmd, log, timeout=None: calls.append(
                (Path(cmd[2]).name, cmd[3:])) or 0
            rec = ac.phase_identity(bench)
        self.assertEqual(len(calls), 3 * len(self.rig.devices))
        for i, dev in enumerate(self.rig.devices.values()):
            tools = [c[0] for c in calls[3 * i:3 * i + 3]]
            self.assertEqual(tools, ["ant_probe.py", "ant_features.py",
                                     "ant_probe.py"], dev.name)
            self.assertEqual(calls[3 * i + 2][1], bench.addr_args(dev))
            self.assertTrue(rec["results"][dev.name]["reset_ok"])


class TestScan(unittest.TestCase):
    @staticmethod
    def dongle(per_device: dict[str, list[float]], opens=(0.0, 4.5),
               closes=(4.4,), end=9.0) -> dict:
        devices = {k: {"sightings": len(t), "per_s": len(t) / 8.9,
                       "opens": len(opens),
                       "opens_heard": len({int(x // 4.5) for x in t}),
                       "first_after_open_median_s": None,
                       "first_after_open_max_s": None}
                   for k, t in per_device.items()}
        total = sum(len(t) for t in per_device.values())
        return {"version": "X", "summary": {
            "seconds": end, "listening_s": 8.9, "opens": len(opens),
            "sightings_total": total, "sightings_per_s": total / 8.9,
            "devices": devices},
            "raw": {"opens": list(opens), "closes": list(closes),
                    "sightings": per_device}}

    def test_scan_metrics_counts_sims_and_keeps_misses(self):
        doc = {"dongles": {
            "006": self.dongle({"53260:0x0B": [0.3, 1.0, 4.9],
                                "53261:0x78": [0.5],
                                "52233:0x11": [0.1, 5.0]}),
            "EE69": self.dongle({"53260:0x0B": [0.1, 4.6, 5.0],
                                 "53261:0x78": [0.2, 4.7]})}}
        m = ac.scan_metrics(doc, {"006": "Garmin", "EE69": "ProMicro"},
                            [53260, 53261])
        g, p = m["Garmin"], m["ProMicro"]
        self.assertEqual(g["sim_devices_heard"], 2)
        self.assertEqual(g["sim_heard_every_open"], 1)   # 53261 missed open 2
        self.assertEqual(p["sim_heard_every_open"], 2)
        firsts = g["devices"]["53261:0x78"]["firsts"]
        self.assertAlmostEqual(firsts[0], 0.5)
        self.assertIsNone(firsts[1], "a miss is kept, not dropped")
        self.assertFalse(g["devices"]["52233:0x11"]["sim"])
        # The parked trainer counts in the total, never in the sim rate.
        self.assertAlmostEqual(g["sim_sightings_per_s"], 4 / 8.9)

    def test_scan_verdicts(self):
        def s(rate, every, n=8):
            return {"sim_sightings_per_s": rate, "sim_heard_every_open": every,
                    "sim_devices_expected": n}
        self.assertEqual(ac.verdict_scan(s(44, 8), s(37, 8))[0], ac.BETTER)
        self.assertEqual(ac.verdict_scan(s(38, 8), s(37, 8))[0], ac.EQUAL)
        self.assertEqual(ac.verdict_scan(s(44, 7), s(37, 8))[0], ac.WORSE)
        self.assertEqual(ac.verdict_scan(s(30, 8), s(37, 8))[0], ac.WORSE)
        self.assertEqual(ac.verdict_scan(None, s(37, 8))[0], ac.INCONCLUSIVE)


class TestRegression(unittest.TestCase):
    def setUp(self):
        self.rig = ac.load_rig(RIG)

    def test_gap_rules(self):
        then = {"kind": "rate", "gap": -2.0, "lo": -2.6, "hi": -1.4}
        worse = {"kind": "rate", "gap": 0.5, "lo": 0.1, "hi": 0.9}
        self.assertTrue(ac.regression_flag(worse, then)[0])
        overlap = {"kind": "rate", "gap": -0.8, "lo": -1.6, "hi": 0.0}
        flagged, text = ac.regression_flag(overlap, then)
        self.assertFalse(flagged, "1.2 pp worse but the intervals overlap")
        self.assertIn("overlap", text)
        small = {"kind": "rate", "gap": -1.5, "lo": -1.8, "hi": -1.2}
        self.assertFalse(ac.regression_flag(small, then)[0])

        def a(gap):
            return {"kind": "acquire", "gap": gap}
        self.assertTrue(ac.regression_flag(a(0.20), a(-0.10))[0])
        self.assertFalse(ac.regression_flag(a(0.10), a(-0.10))[0])

        def u(r):
            return {"kind": "usb", "ratio": r}
        self.assertTrue(ac.regression_flag(u(0.70), u(0.58))[0])
        self.assertFalse(ac.regression_flag(u(0.62), u(0.58))[0])

        def sc(r):
            return {"kind": "scan", "ratio": r}
        self.assertTrue(ac.regression_flag(sc(1.0), sc(1.2))[0])
        self.assertFalse(ac.regression_flag(sc(1.1), sc(1.2))[0])

    def test_gap_interval_brackets_the_gap(self):
        gap, lo, hi = ac.gap_ci((5, 1000), (30, 1000))
        self.assertAlmostEqual(gap, -2.5)
        self.assertLess(lo, gap)
        self.assertGreater(hi, gap)
        self.assertLess(hi, 0.0)

    def test_regression_table_compares_gaps_not_absolutes(self):
        base = [window("loss", 1, {"Garmin": (12, 1200),
                                   "Feather": (2, 1200)})]
        # The room got 4 pp worse for everyone: no flag for the Feather...
        same_gap = [window("loss", 1, {"Garmin": (60, 1200),
                                       "Feather": (50, 1200)})]
        # ...but the Feather alone falling behind is one.
        behind = [window("loss", 1, {"Garmin": (12, 1200),
                                     "Feather": (60, 1200)})]
        doc = {**ac.build_summary(self.rig, base), "records": base}
        for records, flags in ((same_gap, 0), (behind, 1)):
            s = ac.build_summary(self.rig, records,
                                 {"path": "old.json", "doc": doc})
            self.assertEqual(s["regression"]["flags"], flags)
        md = ac.render_markdown(self.rig, s, behind)
        self.assertIn("## Regression vs", md)
        self.assertIn("**FLAG**", md)

    def test_ramp4_is_compared_with_multi_only_on_the_same_split(self):
        rig = ac.load_rig(MARKETING)

        def rec(phase, pairs, counts):
            numbers = list(range(53250, 53250 + len(pairs)))
            tx: dict[str, dict] = {}
            for dn, (t, _) in zip(numbers, pairs):
                tx.setdefault(t, {"device_numbers": []})["device_numbers"] \
                    .append(dn)
            r = ramp_window(len(pairs), counts) if phase == "ramp" else \
                {**ramp_window(len(pairs), counts), "phase": "multi",
                 "rep": 1}
            r.update(profiles=[p for _, p in pairs], device_numbers=numbers,
                     transmitters=tx)
            if phase != "ramp":
                r.pop("count")
            return r
        split = [("5340", "power"), ("54L15", "csc"), ("5340", "heart-rate"),
                 ("54L15", "fec-treadmill")]
        counts = {"Garmin": (40, 1000), "ProMicro": (8, 1000)}
        old = [rec("multi", split, counts)]
        doc = {**ac.build_summary(rig, old), "records": old}
        now = [rec("ramp", split, counts)]
        reg = ac.build_summary(rig, now, {"path": "o", "doc": doc})[
            "regression"]
        self.assertEqual(len(reg["rows"]), 1)
        self.assertIn("same sensors", reg["rows"][0]["note"])
        other = [("5340", "power"), ("5340", "csc"), ("54L15", "heart-rate"),
                 ("54L15", "fec-treadmill")]
        now = [rec("ramp", other, counts)]
        reg = ac.build_summary(rig, now, {"path": "o", "doc": doc})[
            "regression"]
        self.assertEqual(reg["rows"], [])
        self.assertTrue(reg["unmatched"])


try:
    import ant_probe
except SystemExit:  # pyusb missing: ant_probe exits rather than raising
    ant_probe = None


# 12-06 sitting, C_ramp_8_sim_54L15.log, trimmed.
SIM_54L15_RAMP8 = """\
  OK: channel 0 - combined speed and cadence (0x79), device #54250 type 0x79 trans 5, 8086 ticks (4.05 Hz)
  OK: channel 3 - bike radar (car), device #54253 type 0x28 trans 5, 4084 ticks (8.02 Hz)
  ! channel 3: no EVENT_TX within two message periods - falling back to wall-clock pacing.
  channel 0: 1333 messages (1337 expected), 1331 EVENT_TX
    2 sent on the wall-clock fallback
  channel 3: 2357 messages (2648 expected), 2294 EVENT_TX
    63 sent on the wall-clock fallback

FAILED: EVENT_TX pacing did not hold.
"""

# 12-06 ladder steps (summary.json, round A).
GARMIN_1206 = [(-8, 0.0), (-12, 0.83), (-16, 5.81), (-20, 1.25), (-40, 62.2)]
DONGLE_1206 = [(-8, 0.0), (-12, 0.0), (-16, 0.0), (-20, 0.0), (-40, 11.25)]


def steps(pairs):
    return [{"tx_power_dbm": d, "loss_pct": p} for d, p in pairs]


class TestTransmitterView(unittest.TestCase):
    """The transmitter's own skipped slots, beside receiver loss."""

    def test_the_per_channel_lines_give_sent_percent_by_device(self):
        s = ac.parse_sim_log(SIM_54L15_RAMP8)
        self.assertEqual(s["fallbacks"], 65)
        self.assertEqual(s["device_numbers"], [54250, 54253])
        radar = next(c for c in s["channels"] if c["channel"] == 3)
        self.assertEqual((radar["device_number"], radar["events"],
                          radar["expected"], radar["collisions"]),
                         (54253, 2294, 2648, 0))
        self.assertAlmostEqual(s["tx_sent_pct"]["54253"], 86.63, places=2)
        self.assertAlmostEqual(s["tx_sent_pct"]["54250"], 99.55, places=2)

    def test_a_collision_count_is_read_when_present(self):
        text = SIM_54L15_RAMP8.replace(
            "2294 EVENT_TX", "2590 EVENT_TX, 58 collisions")
        radar = next(c for c in ac.parse_sim_log(text)["channels"]
                     if c["channel"] == 3)
        self.assertEqual((radar["events"], radar["collisions"]), (2590, 58))

    def test_the_ramp_table_puts_sent_percent_beside_receiver_loss(self):
        rig = ac.load_rig(MARKETING)
        rec = ramp_window(2, {"Garmin": (100, 1000), "ProMicro": (90, 1000)})
        rec["device_numbers"] = [53250, 54253]
        rec["profiles"] = ["power", "radar"]
        for res in rec["results"].values():
            res["counts"]["per_channel"]["0"]["device_number"] = 54253
        rec["transmitters"] = {
            "54L15": ac.parse_sim_log(SIM_54L15_RAMP8)}
        s = ac.build_summary(rig, [rec])
        view = s["rounds"][0]["metrics"]["ramp transmitters"]["2"]
        radar = next(r for r in view if r["device_number"] == 54253)
        self.assertAlmostEqual(radar["tx_sent_pct"], 86.63, places=2)
        self.assertAlmostEqual(radar["rx_loss_pct"]["Garmin"], 10.0)
        power = next(r for r in view if r["device_number"] == 53250)
        self.assertIsNone(power["tx_sent_pct"])
        md = ac.render_markdown(rig, s, [rec])
        self.assertIn("transmitter sent %", md)
        # Review 2026-12-09 P3: the sent share covers the transmitter's
        # whole run, margin included, and says so (ant_sim gives totals
        # only, so it cannot be cut to the receivers' window).
        self.assertIn("transmitter sent % (whole tx run incl. margin)", md)
        self.assertNotIn("against the receivers'", md)   # older record
        rec["seconds"], rec["tx_seconds"] = 300.0, 330.0
        s = ac.build_summary(rig, [rec])
        view = s["rounds"][0]["metrics"]["ramp transmitters"]["2"]
        self.assertEqual((view[0]["tx_sent_window_s"],
                          view[0]["rx_window_s"]), (330.0, 300.0))
        md = ac.render_markdown(rig, s, [rec])
        self.assertIn("startup and shutdown margin included (330 s against "
                      "the receivers' 300 s)", md)
        self.assertIn("| #54253 | radar | 86.63 | 10.00 | 9.00 |", md)
        # Information only: no verdict is added for it.
        self.assertEqual({v["metric"] for v in s["verdicts"]},
                         {"loss (ramp 2)"})

    def test_report_only_reparses_the_sim_logs(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            (out / "C_ramp_8_sim_54L15.log").write_text(SIM_54L15_RAMP8,
                                                        encoding="utf-8")
            rec = {"phase": "ramp", "round": "C", "rep": 8,
                   "transmitters": {"54L15": {"rc": 1, "fallbacks": 65,
                                              "device_numbers": [],
                                              "paced": False}},
                   "results": {}, "warnings": []}
            self.assertEqual(ac.resanitize([rec], out), 1)
            st = rec["transmitters"]["54L15"]
            self.assertEqual(st["rc"], 1, "the recorded rc is kept")
            self.assertAlmostEqual(st["tx_sent_pct"]["54253"], 86.63,
                                   places=2)
            self.assertEqual(st["log"], "C_ramp_8_sim_54L15.log")
            # Idempotent: a second pass changes nothing.
            self.assertEqual(ac.resanitize([rec], out), 0)


class TestLadderShape(unittest.TestCase):
    def test_a_quieter_rung_back_under_the_target_flags_the_ladder(self):
        why = ac.ladder_non_monotone(steps(GARMIN_1206))
        self.assertIsNotNone(why)
        self.assertIn("-20 dBm", why)
        self.assertIn("-16 dBm", why)

    def test_a_monotone_ladder_and_a_bottom_bracket_are_not_flagged(self):
        self.assertIsNone(ac.ladder_non_monotone(steps(DONGLE_1206)))
        self.assertIsNone(ac.ladder_non_monotone(
            steps([(-8, 0.4), (-12, 0.8), (-16, 2.9), (-20, 3.3),
                   (-40, 100.0)])))
        self.assertIsNone(ac.ladder_non_monotone(None))

    def test_either_side_flagged_makes_the_knee_verdict_inconclusive(self):
        garmin = {"knee_dbm": -15.35, "dial_trustworthy": True,
                  "steps": steps(GARMIN_1206)}
        dongle = {"knee_dbm": -28.9, "dial_trustworthy": True,
                  "steps": steps(DONGLE_1206)}
        v, detail = ac.verdict_knee(dongle, garmin)
        self.assertEqual(v, ac.INCONCLUSIVE)
        self.assertIn("reference's ladder is not monotone", detail)
        v, detail = ac.verdict_knee(garmin, dongle)
        self.assertEqual(v, ac.INCONCLUSIVE)
        self.assertIn("receiver's ladder", detail)
        # Unchanged where both ladders are clean.
        clean = {"knee_dbm": -20.0, "dial_trustworthy": True,
                 "steps": steps(DONGLE_1206)}
        self.assertEqual(ac.verdict_knee(dongle, clean)[0], ac.BETTER)


class TestAcquireJitter(unittest.TestCase):
    def test_on_by_default_seeded_and_reproducible(self):
        cfg = dict(ac.PHASE_DEFAULTS["acquire"], jitter_seed=1234)
        a, b = ac.acquire_jitter_plan(cfg), ac.acquire_jitter_plan(cfg)
        self.assertEqual(a["seed"], 1234)
        self.assertAlmostEqual(a["max_s"], 8182 / 32768)
        da = [a["rng"].uniform(0, a["max_s"]) for _ in range(20)]
        db = [b["rng"].uniform(0, b["max_s"]) for _ in range(20)]
        self.assertEqual(da, db)
        self.assertTrue(all(0 <= d <= a["max_s"] for d in da))
        # Spread over the period, not stuck at one phase.
        self.assertGreater(max(da) - min(da), 0.5 * a["max_s"])

    def test_off_and_unseeded(self):
        self.assertIsNone(ac.acquire_jitter_plan(
            dict(ac.PHASE_DEFAULTS["acquire"], jitter=False)))
        plan = ac.acquire_jitter_plan(dict(ac.PHASE_DEFAULTS["acquire"]))
        self.assertIsInstance(plan["seed"], int)

    def test_the_key_is_accepted_by_the_rig_parser(self):
        raw = minimal_raw(phases=["acquire"])
        rig = ac.parse_rig(ac.apply_overrides(
            raw, ["phases.acquire.jitter=false"]))
        self.assertFalse(rig.phase("acquire")["jitter"])

    def run_cycles(self, jitter, end_by=25.0, seconds=10.0, cycles=5,
                   overrun=0.0):
        """_acquire_cycles on a fake clock: sleep and each receiver run
        advance it; each sleep overruns by `overrun` s. Returns (cycle
        start times, warnings)."""
        clock = [0.0]
        starts = []

        def fake_run(targets, secs, numbers, extra, out, **_kw):
            starts.append(clock[0])
            clock[0] += secs
            return [{"data": {"derived": {"time_to_first_packet_s": 1.0}}}]

        def fake_sleep(s):
            clock[0] += s + overrun

        warnings = []
        with patch.object(ac.time, "monotonic", lambda: clock[0]), \
                patch.object(ac.time, "sleep", fake_sleep), \
                patch.object(ac, "run_targets", fake_run), \
                patch.object(ac, "_targets", lambda receivers: receivers):
            ac._acquire_cycles(SimpleNamespace(out=Path(".")), None,
                               [SimpleNamespace(name="rx")], cycles, seconds,
                               [1], "power", "t", end_by, [], warnings,
                               jitter)
        return starts, warnings

    def test_the_deadline_holds_for_the_jittered_start(self):
        """Review 2026-12-09 P3: the end_by check runs after the delay is
        drawn, so no cycle starts after its latest safe start. Seed 4
        with a 10 s jitter: the third cycle's check is at 23.39 s, inside
        end_by (25 s), but its 3.96 s delay would start it at 27.35 s."""
        plan = ac.acquire_jitter_plan(dict(ac.PHASE_DEFAULTS["acquire"],
                                           jitter_seed=4, jitter_max_s=10.0))
        starts, warnings = self.run_cycles(plan)
        self.assertEqual(len(starts), 2)
        self.assertTrue(all(s <= 25.0 for s in starts), starts)
        self.assertEqual(len(warnings), 1)
        self.assertIn("stopped after 2 cycles", warnings[0])
        self.assertIn("3.96 s start jitter", warnings[0])
        # Only the delays slept are recorded, and the seed reproduces them.
        again = ac.acquire_jitter_plan(dict(ac.PHASE_DEFAULTS["acquire"],
                                            jitter_seed=4, jitter_max_s=10.0))
        self.assertEqual(plan["delays_s"],
                         [round(again["rng"].uniform(0.0, 10.0), 4)
                          for _ in range(2)])
        # Without jitter the check is unchanged: a start at end_by runs.
        starts, warnings = self.run_cycles(None, end_by=20.0)
        self.assertEqual(starts, [0.0, 10.0, 20.0])
        self.assertNotIn("jitter", warnings[0])

    def test_an_overrunning_sleep_does_not_start_a_late_cycle(self):
        """Review 2026-12-09 P3: the check above knows only the planned
        delay. A sleep that overruns by 3 s leaves cycle 2's planned start
        (13.0 s) inside end_by (14.5 s) but its real one (16.0 s) outside,
        so cycle 2 must not run."""
        plan = ac.acquire_jitter_plan(dict(ac.PHASE_DEFAULTS["acquire"],
                                           jitter_seed=4, jitter_max_s=0.001))
        starts, warnings = self.run_cycles(plan, end_by=14.5, overrun=3.0)
        self.assertEqual(len(starts), 1, starts)
        self.assertTrue(all(s <= 14.5 for s in starts), starts)
        self.assertEqual(len(warnings), 1)
        self.assertIn("stopped after 1 cycles", warnings[0])
        self.assertIn("overran the deadline by 1.50", warnings[0])


@unittest.skipIf(ant_probe is None, "pyusb is not installed")
class TestReferenceStickSerial(unittest.TestCase):
    def test_the_garmin_serial_is_cut_at_its_nul(self):
        # The exact descriptor the bench's USB-m returned on 2026-11-07.
        raw = ("006\x00\x06\x9fR\x00\x00\x00\x06\x9fR\x00\x00\x00GRMN\x00"
               "\x86\x00\x00\xa6")
        self.assertEqual(ant_probe._clean_serial(raw), "006")
        self.assertTrue(ant_probe._clean_serial(raw).endswith("006"))

    def test_an_ordinary_serial_is_untouched(self):
        self.assertEqual(ant_probe._clean_serial("755972D7183A6183"),
                         "755972D7183A6183")
        self.assertIsNone(ant_probe._clean_serial(None))


if __name__ == "__main__":
    unittest.main()
