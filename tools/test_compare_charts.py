# SPDX-License-Identifier: Apache-2.0
"""Tests for tools/compare_charts.py.

Fixtures (tools/fixtures/compare/, following tools/fixtures/<topic>/):

- 2026-11-14_summary.json: the 2026-11-14 Garmin comparison summary
  (archive/benchmarks/2026-11-14-garmin-compare, gitignored) with every
  record's `commands` list dropped; all other keys and records kept.
- 2026-11-14_scan_rate.json: that run's scan/scan_rate.json (1.1 MB) with
  raw.sightings THINNED to the first sighting of each device in each scan
  window. summary and raw.opens/closes are untouched, so scan_metrics gives
  the same result as on the full file (checked when it was cut: every
  per-open `firsts` list and every summary figure matched); only the
  in-window sighting times after the first are gone.

Run: python -m unittest tools/test_compare_charts.py
"""

from __future__ import annotations

import contextlib
import copy
import io
import json
import math
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
import ant_compare  # noqa: E402
import compare_charts as cc  # noqa: E402

FIX = TOOLS / "fixtures" / "compare"
SUMMARY = FIX / "2026-11-14_summary.json"
SCAN = FIX / "2026-11-14_scan_rate.json"
RIG = TOOLS / "compare_rigs" / "2026-11-14-rerun.toml"
SIMS = [53900, 53901, 53902, 53903, 54900, 54901, 54902, 54903]
NS = "{http://www.w3.org/2000/svg}"
ALL = ["loss_vs_count", "scan", "usb_latency", "acked", "acquire",
       "sensitivity", "capacity"]


def parse(path: Path) -> ET.Element:
    return ET.parse(path).getroot()


def marks(root: ET.Element, **want) -> list[ET.Element]:
    """Elements carrying data-value whose data-* attributes match `want`."""
    out = []
    for e in root.iter():
        if "data-value" not in e.attrib:
            continue
        if all(e.get(f"data-{k.replace('_', '-')}") == str(v)
               for k, v in want.items()):
            out.append(e)
    return out


def title_of(e: ET.Element) -> str | None:
    t = e.find(f"{NS}title")
    return None if t is None else t.text


def synthetic() -> dict:
    """A small summary in the current schema: Garmin capacity-limited at 16,
    a missed acquisition, a scan miss, a name that needs escaping."""
    loss = {
        "Garmin": [
            {"count": 1, "missed": 2, "sent": 1000},
            {"count": 4, "missed": 30, "sent": 4000},
            {"count": 8, "missed": 120, "sent": 8000},
            {"count": 16, "capacity_limited": True, "channels": 8}],
        "Board <A&B>": [
            {"count": 1, "missed": 1, "sent": 1000},
            {"count": 4, "missed": 8, "sent": 4000},
            {"count": 8, "missed": 20, "sent": 8000},
            {"count": 16, "missed": 64, "sent": 16000}],
    }
    lvc = {}
    for rx, rows in loss.items():
        lvc[rx] = []
        for r in rows:
            if r.get("capacity_limited"):
                lvc[rx].append({**r})
                continue
            p, lo, hi = ant_compare.wilson(r["missed"], r["sent"])
            lvc[rx].append({**r, "point": p, "lo": lo, "hi": hi,
                            "windows": 2, "sources": ["X/ramp/1"],
                            "capacity_limited": False})
    return {
        "reference": "Garmin",
        "meta": {"commit": "abc1234", "date": "2026-12-01", "setup": "test"},
        "devices": {"Garmin": {"stack": "reference"},
                    "Board <A&B>": {"stack": "radiant"}},
        "identity": {"Garmin": {"version": "G1", "channels": 8,
                                "networks": 8, "stack": "reference"},
                     "Board <A&B>": {"version": "R1", "channels": 32,
                                     "networks": 3, "stack": "radiant"}},
        "loss_vs_count": lvc,
        "rounds": [{
            "round": "X", "transmitters": ["DK"],
            "receivers": ["Garmin", "Board <A&B>"],
            "metrics": {
                "acquire": {
                    "Garmin": {"n": 10, "acquired": 4, "misses": 6,
                               "median": math.inf, "q1": 0.2,
                               "q3": math.inf},
                    "Board <A&B>": {"n": 10, "acquired": 10, "misses": 0,
                                    "median": 0.125, "q1": 0.1,
                                    "q3": 0.2}},
                "acked": {
                    "Garmin": {"sent": 100, "completed": 90, "failed": 10,
                               "peer_received": 95, "blocks": 1,
                               "errors": 0},
                    "Board <A&B>": {"sent": 100, "completed": 99,
                                    "failed": 1, "peer_received": 100,
                                    "blocks": 1, "errors": 0}},
                "ladder": {
                    "Garmin": {"knee_dbm": -10.0, "dial_trustworthy": True,
                               "reason": "r", "steps": [
                                   {"tx_power_dbm": 0, "loss_pct": 0.5,
                                    "loss_basis": "master_sent",
                                    "rssi_dbm_mean": None},
                                   {"tx_power_dbm": -10, "loss_pct": None,
                                    "loss_basis": None,
                                    "rssi_dbm_mean": None},
                                   {"tx_power_dbm": -20, "loss_pct": 40.0,
                                    "loss_basis": "master_sent",
                                    "rssi_dbm_mean": None}]},
                    "Board <A&B>": {"knee_dbm": None,
                                    "dial_trustworthy": False,
                                    "reason": "no knee", "steps": [
                                        {"tx_power_dbm": 0, "loss_pct": 0.0,
                                         "loss_basis": "master_sent",
                                         "rssi_dbm_mean": None},
                                        {"tx_power_dbm": -20,
                                         "loss_pct": 12.5,
                                         "loss_basis": "master_sent",
                                         "rssi_dbm_mean": None}]}}},
            "verdicts": [], "warnings": []}],
        "usb": {"metrics": {
            "Garmin": {"p50": 0.6, "p90": 0.65, "p99": 0.75, "max": 4.0,
                       "mean": 0.62, "timeouts": 0, "msgs_per_s": 2000.0},
            "Board <A&B>": {"p50": 0.35, "p90": 0.4, "p99": 0.6, "max": 9.0,
                            "mean": 0.4, "timeouts": 0,
                            "msgs_per_s": 3000.0}}, "verdicts": []},
        "scan": {"round": "S", "seconds": 60.0, "reopen": 4.5,
                 "sim_numbers": [100], "metrics": {
                     "Garmin": {
                         "label": "006", "version": "G1",
                         "sightings_per_s": 5.0, "sightings_total": 300,
                         "listening_s": 60.0, "opens": 3,
                         "sim_devices_expected": 1, "sim_devices_heard": 1,
                         "sim_heard_every_open": 0,
                         "sim_sightings_per_s": 4.0,
                         "devices": {"100:0x0B": {
                             "sightings": 240, "per_s": 4.0, "opens": 3,
                             "opens_heard": 2, "sim": True,
                             "firsts": [0.25, None, 0.5]}}},
                     "Board <A&B>": {
                         "label": "SER", "version": "R1",
                         "sightings_per_s": 6.0, "sightings_total": 360,
                         "listening_s": 60.0, "opens": 3,
                         "sim_devices_expected": 1, "sim_devices_heard": 1,
                         "sim_heard_every_open": 1,
                         "sim_sightings_per_s": 4.5,
                         "devices": {"100:0x0B": {
                             "sightings": 270, "per_s": 4.5, "opens": 3,
                             "opens_heard": 3, "sim": True,
                             "firsts": [0.125, 0.0625, 0.25]}}}}},
        "verdicts": [],
        "records": [],
    }


class Base(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.out = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    def render(self, summary, **kw):
        return cc.render_all(summary, self.out, **kw)

    def assert_well_formed(self, name):
        root = parse(self.out / f"{name}.svg")
        self.assertEqual(root.tag, f"{NS}svg")
        self.assertEqual(root.get("width"), str(cc.WIDTH))
        self.assertTrue(title_of(root), f"{name} has no title")
        text = (self.out / f"{name}.svg").read_text(encoding="utf-8")
        for bad in ("nan", "inf ", "Infinity", "http-equiv", "<script",
                    "@import", "href="):
            self.assertNotIn(bad, text, f"{name} contains {bad!r}")
        for e in marks(root):
            self.assertTrue(title_of(e), f"{name}: data mark without title")
        return root


class RealDataTest(Base):
    """The 2026-11-14 run, as the preview renders it."""

    @classmethod
    def setUpClass(cls):
        cls.summary = json.loads(SUMMARY.read_text(encoding="utf-8"))
        cls.rig = ant_compare.load_rig(RIG)

    def test_fixtures_are_small(self):
        self.assertLess(SUMMARY.stat().st_size, 300_000)
        self.assertLess(SCAN.stat().st_size, 400_000)
        for rec in self.summary["records"]:
            self.assertNotIn("commands", rec)

    def test_every_chart_renders_and_parses(self):
        lines = self.render(self.summary, rig=self.rig, scan_json=SCAN,
                            sim_numbers=SIMS, commit="699e884",
                            date="2026-11-14")
        self.assertEqual(len(lines), len(ALL))
        for name in ALL:
            self.assertIn(str(self.out / f"{name}.svg"), lines)
            root = self.assert_well_formed(name)
            text = ET.tostring(root, encoding="unicode")
            self.assertIn("2026-11-14 · 699e884", text)

    def test_loss_points_are_ant_compare_pooled_values(self):
        self.render(self.summary, rig=self.rig)
        root = parse(self.out / "loss_vs_count.svg")
        lvc = ant_compare.loss_vs_count(self.summary["records"])
        self.assertEqual(sorted(r["count"] for r in lvc["Garmin"]), [1, 4])
        for rx, rows in lvc.items():
            for r in rows:
                got = marks(root, series=rx, count=r["count"])
                self.assertEqual(len(got), 1, (rx, r["count"]))
                self.assertEqual(float(got[0].get("data-value")),
                                 r["point"])
                tip = title_of(got[0])
                self.assertIn(f"{r['missed']} of {r['sent']} missed", tip)
                self.assertIn(f"{r['windows']} window", tip)

    def test_reference_first_then_rig_order(self):
        ctx = cc.Ctx(self.summary, self.rig)
        self.assertEqual(ctx.order,
                         ["Garmin", "ProMicro", "Dongle", "5340", "54L15"])
        self.assertEqual(ctx.color("Garmin"), cc.REF_COLOR)
        self.assertTrue(all(ctx.color(n) in cc.BLUES
                            for n in ctx.order[1:]))

    def test_usb_acked_acquire_capacity_values(self):
        self.render(self.summary, rig=self.rig)
        usb = parse(self.out / "usb_latency.svg")
        for rx, m in self.summary["usb"]["metrics"].items():
            for stat in ("p50", "p99"):
                (e,) = marks(usb, series=rx, stat=stat)
                self.assertEqual(float(e.get("data-value")), m[stat])
                self.assertIn(f"{m[stat]:.3f} ms", title_of(e))
        acked = parse(self.out / "acked.svg")
        acq = parse(self.out / "acquire.svg")
        for rnd in self.summary["rounds"]:
            for rx, a in rnd["metrics"].get("acked", {}).items():
                (e,) = marks(acked, series=rx, round=rnd["round"])
                p = 100.0 * (a["sent"] - a["completed"]) / a["sent"]
                self.assertAlmostEqual(float(e.get("data-value")), p)
                self.assertIn(f"{a['sent'] - a['completed']} of "
                              f"{a['sent']}", title_of(e))
            for rx, a in rnd["metrics"].get("acquire", {}).items():
                (e,) = marks(acq, series=rx, round=rnd["round"])
                self.assertEqual(float(e.get("data-value")), a["median"])
        cap = parse(self.out / "capacity.svg")
        for rx, ident in self.summary["identity"].items():
            (e,) = marks(cap, series=rx, field="channels")
            self.assertEqual(e.get("data-value"), str(ident["channels"]))

    def test_sensitivity_draws_every_recorded_rung(self):
        self.render(self.summary, rig=self.rig)
        root = parse(self.out / "sensitivity.svg")
        for rnd in self.summary["rounds"]:
            for rx, lad in rnd["metrics"].get("ladder", {}).items():
                want = [s for s in lad["steps"]
                        if s.get("loss_pct") is not None]
                got = marks(root, series=rx, round=rnd["round"])
                self.assertEqual(len(got), len(want), (rnd["round"], rx))

    def test_scan_from_json_matches_scan_metrics(self):
        self.render(self.summary, rig=self.rig, scan_json=SCAN,
                    sim_numbers=SIMS)
        root = parse(self.out / "scan.svg")
        names = {d.target.value: d.name for d in self.rig.devices.values()}
        want = ant_compare.scan_metrics(
            json.loads(SCAN.read_text(encoding="utf-8")), names, SIMS)
        self.assertEqual(set(want), {"Garmin", "ProMicro", "Dongle"})
        for rx, m in want.items():
            bars = [e for e in marks(root, series=rx)
                    if e.tag == f"{NS}path"]
            self.assertEqual(len(bars), 1)
            self.assertEqual(float(bars[0].get("data-value")),
                             m["sim_sightings_per_s"])
            dots = [e for e in marks(root, series=rx)
                    if e.tag == f"{NS}circle"]
            firsts = [t for d in m["devices"].values() if d["sim"]
                      for t in d["firsts"]]
            self.assertEqual(len(dots), len(firsts))

    def test_scan_skipped_without_scan_data(self):
        lines = self.render(self.summary, rig=self.rig)
        self.assertIn("skipped scan: no scan metrics in the summary and no "
                      "--scan-json given", lines)
        self.assertFalse((self.out / "scan.svg").exists())

    def test_falls_back_to_identity_without_rig_or_devices(self):
        lines = self.render(self.summary)
        self.assertEqual(len([ln for ln in lines
                              if not ln.startswith("skipped")]), 6)
        ctx = cc.Ctx(self.summary)
        self.assertEqual(ctx.order[0], "Garmin")
        self.assertTrue(ctx.is_board("ProMicro"))
        self.assertEqual(ctx.date, "2026-11-15")   # from `generated`

    def test_cli_prints_one_line_per_chart_and_exits_zero(self):
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = cc.main([str(SUMMARY), "--out", str(self.out), "--rig",
                          str(RIG), "--commit", "699e884", "--date",
                          "2026-11-14"])
        self.assertEqual(rc, 0)
        lines = buf.getvalue().splitlines()
        self.assertEqual(len(lines), len(ALL))
        self.assertEqual(lines[1], "skipped scan: no scan metrics in the "
                                   "summary and no --scan-json given")


class SyntheticTest(Base):
    def test_garmin_stops_at_8_with_capacity_marker(self):
        self.render(synthetic())
        root = self.assert_well_formed("loss_vs_count")
        lines = [e for e in root.iter(f"{NS}polyline")
                 if e.get("data-series") == "Garmin"]
        self.assertEqual(len(lines), 1)
        self.assertEqual(lines[0].get("data-counts").split(",")[-1], "8")
        self.assertEqual(marks(root, series="Garmin", count=16), [])
        caps = [e for e in root.iter() if e.get("data-capacity") == "1"]
        self.assertEqual(len(caps), 1)
        cap = caps[0]
        self.assertEqual(cap.get("data-series"), "Garmin")
        self.assertEqual(cap.get("data-count"), "16")
        self.assertIn("not supported (8-channel limit)", title_of(cap))
        texts = " ".join(t.text or "" for t in root.iter(f"{NS}text"))
        self.assertIn("Garmin: not supported (8-channel limit)", texts)
        # The board that can track 16 is drawn there.
        (b16,) = marks(root, series="Board <A&B>", count=16)
        self.assertAlmostEqual(float(b16.get("data-value")), 0.4)

    def test_every_chart_and_escaping(self):
        lines = self.render(synthetic())
        self.assertEqual([ln for ln in lines if ln.startswith("skipped")],
                         [])
        for name in ALL:
            root = self.assert_well_formed(name)
            self.assertIn("2026-12-01 · abc1234",
                          ET.tostring(root, encoding="unicode"))
        raw = (self.out / "usb_latency.svg").read_text(encoding="utf-8")
        self.assertIn("Board &lt;A&amp;B&gt;", raw)

    def test_missed_acquisition_is_a_miss_not_a_number(self):
        self.render(synthetic())
        root = parse(self.out / "acquire.svg")
        (g,) = marks(root, series="Garmin", round="X")
        self.assertEqual(g.get("data-value"), "miss")
        self.assertIn("median miss", title_of(g))
        self.assertIn("6 missed", title_of(g))
        self.assertIn("Garmin miss", title_of(root))
        (b,) = marks(root, series="Board <A&B>", round="X")
        self.assertEqual(float(b.get("data-value")), 0.125)

    def test_scan_miss_is_drawn_hollow_in_the_missed_lane(self):
        self.render(synthetic())
        root = parse(self.out / "scan.svg")
        miss = marks(root, series="Garmin", value="miss")
        self.assertEqual(len(miss), 1)
        self.assertEqual(miss[0].get("fill"), cc.SURFACE)
        self.assertIn("open 2: missed", title_of(miss[0]))
        hits = [e for e in marks(root, series="Garmin")
                if e.tag == f"{NS}circle" and e.get("data-value") != "miss"]
        self.assertEqual(sorted(float(e.get("data-value")) for e in hits),
                         [0.25, 0.5])

    def test_ladder_rung_without_loss_is_left_blank(self):
        self.render(synthetic())
        root = parse(self.out / "sensitivity.svg")
        got = marks(root, series="Garmin", round="X")
        self.assertEqual(sorted(e.get("data-dbm") for e in got),
                         ["-20", "0"])
        # A missing rung breaks the line rather than bridging it.
        self.assertEqual([e for e in root.iter(f"{NS}polyline")
                          if e.get("data-series") == "Garmin"], [])

    def test_missing_metrics_skip_their_charts(self):
        s = synthetic()
        del s["usb"]
        del s["scan"]
        for rnd in s["rounds"]:
            rnd["metrics"].pop("ladder")
            rnd["metrics"].pop("acked")
        s["identity"] = {}
        lines = self.render(s)
        for name in ("usb_latency", "scan", "sensitivity", "acked",
                     "capacity"):
            self.assertTrue(any(ln.startswith(f"skipped {name}: ")
                                for ln in lines), name)
            self.assertFalse((self.out / f"{name}.svg").exists(), name)
        for name in ("loss_vs_count", "acquire"):
            self.assertTrue((self.out / f"{name}.svg").exists(), name)

    def test_empty_summary_skips_everything(self):
        lines = self.render({"reference": "Garmin", "records": []})
        self.assertEqual(len(lines), len(ALL))
        self.assertTrue(all(ln.startswith("skipped ") for ln in lines))
        self.assertEqual(list(self.out.iterdir()), [])

    def test_loss_vs_count_computed_from_records_when_absent(self):
        s = synthetic()
        del s["loss_vs_count"]
        s["records"] = [{"phase": "loss", "round": "X", "rep": 1,
                         "device_numbers": [1],
                         "results": {"Garmin": {"counts": {"missed": 3,
                                                           "sent": 600}}}}]
        self.render(s)
        root = parse(self.out / "loss_vs_count.svg")
        (e,) = marks(root, series="Garmin", count=1)
        self.assertAlmostEqual(float(e.get("data-value")), 0.5)

    def test_capacity_unreported_field_is_said_not_invented(self):
        s = copy.deepcopy(synthetic())
        del s["identity"]["Garmin"]["networks"]
        self.render(s)
        root = parse(self.out / "capacity.svg")
        (e,) = marks(root, series="Garmin", field="networks")
        self.assertEqual(e.get("data-value"), "")
        self.assertIn("not reported", title_of(e))


if __name__ == "__main__":
    unittest.main()
