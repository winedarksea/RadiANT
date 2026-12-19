#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""tools/ec_trace_runner.py: every scenario trace of
tests/vectors/ecomp/traces passes on both bindings, the bindings agree (the
acceptance criterion of future-components section 6), and the runner fails
a trace that is wrong."""

from __future__ import annotations

import contextlib
import copy
import io
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import ec_reference as R  # noqa: E402
import ec_trace_runner as T  # noqa: E402


class TraceFiles(unittest.TestCase):
    def test_every_trace_passes(self):
        files = T.trace_files()
        self.assertGreaterEqual(len(files), 8)
        for path in files:
            with self.subTest(path.name):
                fr = T.run_file(path)
                for r in fr.results:
                    self.assertIsNone(r.error, "%s [%s]: %s" % (
                        r.name, r.binding, r.error))
                    bad = [(s.index, s.problems) for s in r.steps if not s.ok]
                    self.assertEqual(bad, [], "%s [%s]" % (r.name, r.binding))
                self.assertEqual(fr.cross, [])

    def test_every_hex_is_captured(self):
        for path in T.trace_files():
            self.assertNotIn('"hex": "?"', path.read_text(encoding="utf-8"),
                             path.name)

    def test_every_reference_device_is_traced(self):
        used = set()
        for path in T.trace_files():
            for scn in T.load(path)["scenarios"]:
                if "device" in scn:
                    used.add(scn["device"])
                for spec in scn.get("devices", {}).values():
                    used.add(spec if isinstance(spec, str) else spec.get("ref"))
        self.assertEqual(set(R.REFERENCE) - used, set())

    def test_cli_summary(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertEqual(T.main([str(T.TRACES / "fan.json")]), 0)
        self.assertIn("all pass", out.getvalue())


class RunnerCatchesWrongTraces(unittest.TestCase):
    def scenario(self, name="fan.json", index=0):
        return copy.deepcopy(T.load(T.TRACES / name)["scenarios"][index])

    def test_a_wrong_byte_fails(self):
        scn = self.scenario("aero.json")
        item = scn["steps"][0]["expect"]["pages"][0]
        item["hex"] = item["hex"][:-2] + ("00" if item["hex"][-2:] != "00"
                                          else "01")
        r = T.run_scenario(scn, "radiant")
        self.assertFalse(r.steps[0].ok)

    def test_a_wrong_outcome_fails(self):
        scn = self.scenario("tire.json", 0)
        for step in scn["steps"]:
            if step.get("id") == "fine":
                step["expect"]["result"] = ["EXECUTING", "R_NONE"]
        r = T.run_scenario(scn, "ble")
        self.assertTrue(any(not s.ok for s in r.steps))

    def test_bindings_that_disagree_fail_the_cross_check(self):
        a = T.ScenarioResult("f", "s", "radiant", [], {"x:y": [3, 0]}, [])
        b = T.ScenarioResult("f", "s", "ble", [], {"x:y": [8, 3]}, [])
        self.assertTrue(T.cross_check("s", [a, b]))

    def test_unknown_action_is_an_error(self):
        scn = {"name": "bad", "device": "fan-three-speed",
               "steps": [{"do": "teleport"}]}
        self.assertIsNotNone(T.run_scenario(scn, "radiant").error)

    def test_list_parameter_keys(self):
        self.assertEqual(T.param_key("29.2"), (29, 2))
        self.assertEqual(T.param_key("16"), 16)


if __name__ == "__main__":
    unittest.main()
