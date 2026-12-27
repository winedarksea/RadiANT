#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Tests for tools/ant_verify.py's multi-channel accounting. No hardware.

Everything here runs through the `--replay` path against
`vectors/handmade-multichannel.antcap`, so the code under test is the same
code a bench run executes - the analyser, the pairing of the per-channel
arguments, the derived block - with only the radio replaced by a file.

Three properties are worth more than the rest, and each has a way of quietly
going wrong:

  * PER-CHANNEL FIGURES MUST NOT POOL. The defect this measurement exists for
    costs whole slots on one channel of a pair and leaves the other untouched,
    so an aggregate halves it. The vector's two streams therefore have
    deliberately different losses, and the test asserts the two numbers
    separately rather than asserting their average.
  * THE AGGREGATE MUST KEEP ITS OLD MEANING. `ant_ab.py`'s loss gate reads
    `derived.loss_exact_pct`, and every baseline in archive/benchmarks/ is a
    single-channel run. On one channel the aggregate has to be that channel's
    own figure, to the bit.
  * A MISSING FIGURE MUST NOT READ AS ZERO. `loss_exact_pct` is None when the
    transmitter's counter cannot be trusted, because a gate that reads a
    zero passes and a gate that reads a missing field fails.
"""

from __future__ import annotations

import contextlib
import io
import json
import math
import os
import sys
import tempfile
import unittest
import unittest.mock

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])

import ant_ab  # noqa: E402
import ant_pages as ap  # noqa: E402

try:
    import ant_verify
except SystemExit:  # pragma: no cover - pyusb missing
    # ant_verify exits rather than raises when pyusb is absent; that would
    # otherwise take the whole test run down (test_ant_sim.py does the same).
    ant_verify = None

HERE = os.path.dirname(os.path.abspath(__file__))
VECTOR = os.path.join(HERE, "vectors", "handmade-multichannel.antcap")
SCHEMA_PATH = os.path.join(HERE, "..", "archive", "benchmarks",
                           "baseline.schema.json")

# What the vector was cut to contain, restated here rather than read out of
# the file. The comment block at the top of the .antcap claims 1 deleted page
# 0x10 on #4660 and 6 on #4661; if a regenerated vector ever disagrees with
# that claim, these numbers are what says so.
DEVICE_A, DEVICE_B = 4660, 4661
MISSED_A, MISSED_B = 1, 6
SENT = 159


def replay(*extra: str, path: str = VECTOR) -> dict:
    """Run ant_verify.py's --replay path and return the result document.

    Through main() and argparse rather than by calling the analyser directly:
    the argument pairing is half of what this change adds, and a test that
    constructs the analysers itself would not exercise it.

    Narration goes to stderr under `--json -` and is swallowed here; the
    return value is deliberately not checked, because a vector with holes cut
    into it is supposed to fail the loss check.
    """
    argv = ["ant_verify.py", "--replay", path, "--json", "-", *extra]
    out, err = io.StringIO(), io.StringIO()
    with (contextlib.redirect_stdout(out), contextlib.redirect_stderr(err),
            unittest.mock.patch.object(sys, "argv", argv)):
        ant_verify.main()
    return json.loads(out.getvalue())


def one_stream_capture(device_number: int, directory: str) -> str:
    """The vector with one sensor's packets kept, for the legacy shape.

    Cut from the same file rather than written separately so that the
    single-channel and multi-channel assertions are about the same packets.
    """
    records = [record for record in ap.read_capture(VECTOR)
               if record[2] == device_number]
    path = os.path.join(directory, f"one-{device_number}.antcap")
    ap.write_capture(path, records)
    return path


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class PerChannelArguments(unittest.TestCase):
    """`--channel` and friends, expanded to one value per channel."""

    def expand(self, values, count, **kwargs):
        return ant_verify.per_channel_args(values, count, "--x", **kwargs)

    def test_absent_is_the_default_everywhere(self):
        self.assertEqual(self.expand(None, 3, default=57), [57, 57, 57])

    def test_given_once_it_applies_to_every_channel(self):
        self.assertEqual(self.expand([78], 3, default=57), [78, 78, 78])

    def test_given_once_a_ramping_argument_counts_up(self):
        # The behaviour --channel has always had: one --channel with several
        # --profile flags opens consecutive channels. Bench scripts rely on
        # it, so it is pinned here rather than left to be rediscovered.
        self.assertEqual(self.expand([4], 3, default=0, ramp=True), [4, 5, 6])

    def test_a_wildcard_is_never_ramped(self):
        # 0 means "any device". Ramping it to 1 would pin channel 1 to a real
        # device number nobody asked for, and the run would then report the
        # resulting silence as loss.
        self.assertEqual(
            self.expand([0], 3, default=0, ramp=True, wildcard=0), [0, 0, 0])

    def test_repeated_it_pairs_positionally(self):
        self.assertEqual(self.expand([2, 9, 4], 3, default=0, ramp=True),
                         [2, 9, 4])

    def test_a_partial_pairing_is_refused_rather_than_zipped_short(self):
        # Silently truncating would attribute channel 2's setting to channel
        # 3 and report the result as a measurement.
        with self.assertRaises(SystemExit) as caught:
            self.expand([2, 9], 3, default=0)
        self.assertIn("--x", str(caught.exception))


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class ChannelsDefaultToARamp(unittest.TestCase):
    """Several channels with no --channel open 0, 1, ... rather than 0, 0.

    Until 2026-11-07 an absent --channel expanded to 0 on every channel, which
    the repeat refusal then rejected - so the --profile-alone form, the one
    ant_compare.py and ant_multi_verify.py hand down, failed on every
    multi-profile run before a single packet was read.
    """

    def test_two_profiles_alone_match_the_explicit_ramp(self):
        implicit = replay("--profile", "power", "--profile", "power",
                          "--device-number", str(DEVICE_A),
                          "--device-number", str(DEVICE_B))
        explicit = replay("--profile", "power", "--profile", "power",
                          "--channel", "0", "--device-number", str(DEVICE_A),
                          "--channel", "1", "--device-number", str(DEVICE_B))
        self.assertEqual(len(implicit["derived"]["per_channel"]), 2)
        self.assertEqual(implicit["derived"]["per_channel"],
                         explicit["derived"]["per_channel"])


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class MultiChannelReplay(unittest.TestCase):
    """Two sensors in one capture, counted apart."""

    @classmethod
    def setUpClass(cls):
        cls.result = replay("--channel", "0", "--device-number", str(DEVICE_A),
                            "--channel", "1", "--device-number", str(DEVICE_B))
        cls.per_channel = cls.result["derived"]["per_channel"]

    def test_each_channel_gets_its_own_entry_keyed_by_channel(self):
        self.assertEqual(sorted(self.per_channel), ["0", "1"])

    def test_the_two_channels_report_their_own_exact_loss(self):
        self.assertAlmostEqual(self.per_channel["0"]["loss_exact_pct"],
                               100.0 * MISSED_A / SENT)
        self.assertAlmostEqual(self.per_channel["1"]["loss_exact_pct"],
                               100.0 * MISSED_B / SENT)

    def test_the_missing_packets_are_counted_not_estimated(self):
        # From the transmitter's own event counter, so these are integers and
        # not a division by a nominal period.
        self.assertEqual(self.per_channel["0"]["exact_missed"], MISSED_A)
        self.assertEqual(self.per_channel["1"]["exact_missed"], MISSED_B)
        self.assertEqual(self.per_channel["0"]["exact_sent"], SENT)
        self.assertEqual(self.per_channel["1"]["exact_sent"], SENT)

    def test_a_channel_is_attributed_to_the_device_it_was_paired_with(self):
        self.assertEqual(self.per_channel["0"]["device_number"], DEVICE_A)
        self.assertEqual(self.per_channel["1"]["device_number"], DEVICE_B)

    def test_the_aggregate_pools_the_counters(self):
        self.assertAlmostEqual(self.result["derived"]["loss_exact_pct"],
                               100.0 * (MISSED_A + MISSED_B) / (2 * SENT))

    def test_one_channel_can_fail_while_the_other_passes(self):
        # The property the whole change is for. If per-channel state had
        # leaked between analysers, a stream with six holes in it would drag
        # the clean one down with it and the two verdicts would agree.
        verdicts = {c["profile"]: c["pass"] for c in self.result["channels"]}
        self.assertEqual(verdicts, {f"power #{DEVICE_A}": True,
                                    f"power #{DEVICE_B}": False})

    def test_the_streams_are_not_merged_into_one(self):
        self.assertEqual(len(self.result["channels"]), 2)

    def test_replay_reports_no_unexplained_loss_figure_at_all(self):
        # A capture records payloads, not channel events, so there are no
        # RX_FAILs to account the holes with. None, never 0: "nobody asked the
        # radio" and "the radio reported nothing" are different answers, and
        # ant_ab.py fails a missing field where it would pass a zero.
        self.assertIsNone(self.result["derived"]["unexplained_loss"])


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class AnEmptyReplayFails(unittest.TestCase):
    """A capture with no packets measured nothing, so it cannot pass.

    Every pass check is "all channels pass", and all() of no channels is
    true: before this fault existed an empty capture reported PASS.
    """

    def run_main(self, path: str, *extra: str) -> tuple[int, str]:
        # main() directly, not replay(): the exit code is the point here.
        argv = ["ant_verify.py", "--replay", path, *extra]
        out, err = io.StringIO(), io.StringIO()
        with (contextlib.redirect_stdout(out), contextlib.redirect_stderr(err),
                unittest.mock.patch.object(sys, "argv", argv)):
            rc = ant_verify.main()
        return rc, out.getvalue()

    def setUp(self):
        holder = tempfile.TemporaryDirectory()
        self.addCleanup(holder.cleanup)
        self.path = os.path.join(holder.name, "empty.antcap")
        ap.write_capture(self.path, [])

    def test_the_json_fails_and_names_the_fault(self):
        rc, out = self.run_main(self.path, "--json", "-")
        result = json.loads(out)
        self.assertEqual(rc, 1)
        self.assertFalse(result["pass"])
        self.assertIn("replay holds no sensor streams",
                      result["window_faults"])

    def test_the_text_report_fails_and_names_the_fault(self):
        rc, out = self.run_main(self.path)
        self.assertEqual(rc, 1)
        self.assertIn("! replay holds no sensor streams", out)
        self.assertIn("FAILED", out)


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class ChannelsAreNotInventedOnReplay(unittest.TestCase):
    """A capture carries no channel numbers, and none are guessed."""

    def test_without_a_pairing_the_channel_is_null_and_the_key_is_the_stream(self):
        result = replay()
        per_channel = result["derived"]["per_channel"]
        self.assertEqual(sorted(per_channel),
                         [f"power #{DEVICE_A}", f"power #{DEVICE_B}"])
        for entry in per_channel.values():
            self.assertIsNone(entry["channel"])

    def test_the_figures_are_the_same_either_way(self):
        # Labelling is the only thing the pairing changes. If it changed a
        # number, the operator's command line would be an input to the
        # measurement.
        without = replay()["derived"]["loss_exact_pct"]
        with_pairing = replay("--channel", "0",
                              "--device-number", str(DEVICE_A),
                              "--channel", "1",
                              "--device-number", str(DEVICE_B))
        self.assertAlmostEqual(without,
                               with_pairing["derived"]["loss_exact_pct"])

    def test_a_ramped_device_number_reproduces_a_live_runs_pairing(self):
        # #4660 on channel 0 and #4661 on channel 1 is what a live run with a
        # single ramped --device-number would have opened, so a capture it
        # recorded replays with its channel labels intact.
        result = replay("--channel", "0", "--device-number", str(DEVICE_A),
                        "--profile", "power", "--profile", "power")
        self.assertEqual(sorted(result["derived"]["per_channel"]), ["0", "1"])


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class SingleChannelIsUnchanged(unittest.TestCase):
    """The aggregate must still mean what every baseline recorded it to mean."""

    @classmethod
    def setUpClass(cls):
        cls._directory = tempfile.TemporaryDirectory()
        path = one_stream_capture(DEVICE_B, cls._directory.name)
        cls.result = replay("--channel", "0", "--device-number", str(DEVICE_B),
                            path=path)

    @classmethod
    def tearDownClass(cls):
        cls._directory.cleanup()

    def test_one_channel_makes_the_aggregate_that_channels_own_figure(self):
        # Not almost-equal: on one channel the pooled expression must reduce
        # to the same arithmetic, or the loss gate is reading a different
        # number from the one archive/benchmarks/ was filled with.
        self.assertEqual(len(self.result["channels"]), 1)
        self.assertEqual(self.result["derived"]["loss_exact_pct"],
                         self.result["channels"][0]["exact_loss"]["loss_pct"])

    def test_the_other_aggregates_reduce_to_the_one_channel_too(self):
        channel = self.result["channels"][0]
        derived = self.result["derived"]
        self.assertEqual(derived["loss_pct"], channel["loss_pct"])
        self.assertEqual(derived["accumulator_violations"],
                         channel["violations"]["count"])
        self.assertAlmostEqual(derived["timing_offgrid_host_ms"],
                               channel["jitter"]["offgrid_host_s"] * 1000.0)

    def test_one_channel_still_produces_a_per_channel_block(self):
        # Cheap, and it is what lets a future baseline carry both without a
        # special case for the single-channel runs.
        self.assertIn("0", self.result["derived"]["per_channel"])

    def test_the_single_channel_figure_matches_the_multi_channel_one(self):
        # The same packets, analysed alone and analysed beside another
        # sensor, must give the same number. If they differ, per-channel
        # state is leaking between analysers - which is the failure mode the
        # whole per-channel accounting exists to rule out.
        beside = replay("--channel", "0", "--device-number", str(DEVICE_A),
                        "--channel", "1", "--device-number", str(DEVICE_B))
        self.assertEqual(
            self.result["derived"]["per_channel"]["0"]["loss_exact_pct"],
            beside["derived"]["per_channel"]["1"]["loss_exact_pct"])


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class DerivedBlock(unittest.TestCase):
    """derive(), on documents assembled here so the edges can be reached."""

    def channel(self, **overrides) -> dict:
        one = {
            "profile": "power #1",
            "channel": 0,
            "device_number": 1,
            "packets": 100,
            "expected_packets": 100.0,
            "loss_pct": 0.0,
            "jitter": {"offgrid_host_s": 0.0026, "offgrid_radio_s": 9e-06},
            "signal": {"n": 100, "mean_dbm": -35.0},
            "exact_loss": {"scope": "message", "missed": 1, "sent": 100,
                           "loss_pct": 1.0},
            "violations": {"count": 0, "first": []},
        }
        one.update(overrides)
        return one

    def test_a_channel_with_no_trustworthy_counter_reports_none(self):
        # A real power meter's event counter stops when the rider coasts, so
        # it cannot be used to count messages. That must read as "no figure",
        # never as "no loss".
        derived = ant_verify.derive(
            {"channels": [self.channel(exact_loss=None)]})
        self.assertIsNone(derived["loss_exact_pct"])
        self.assertIsNone(derived["per_channel"]["0"]["loss_exact_pct"])

    def test_the_aggregate_is_a_ratio_of_sums_not_a_mean_of_ratios(self):
        # 1 of 100 and 30 of 900: pooled is 31/1000 = 3.1 %, while the mean of
        # the two ratios is 2.17 %. A mean would give a channel that heard a
        # hundred packets the same weight as one that heard nine hundred.
        derived = ant_verify.derive({"channels": [
            self.channel(),
            self.channel(channel=1, exact_loss={"scope": "message",
                                                "missed": 30, "sent": 900,
                                                "loss_pct": 100.0 * 30 / 900}),
        ]})
        self.assertAlmostEqual(derived["loss_exact_pct"], 3.1)

    def test_a_nan_loss_becomes_null_rather_than_invalid_json(self):
        # An unknown device type has no period, so there is no denominator and
        # loss_pct is a genuine NaN. NaN is not JSON.
        derived = ant_verify.derive({"channels": [
            self.channel(loss_pct=float("nan"), expected_packets=0.0),
        ]})
        self.assertIsNone(derived["per_channel"]["0"]["loss_pct"])
        self.assertFalse(
            any(isinstance(v, float) and math.isnan(v)
                for v in derived.values() if isinstance(v, float)))

    def test_timing_takes_the_worst_channel_and_not_the_mean(self):
        derived = ant_verify.derive({"channels": [
            self.channel(),
            self.channel(channel=1,
                         jitter={"offgrid_host_s": 0.004,
                                 "offgrid_radio_s": None}),
        ]})
        self.assertAlmostEqual(derived["timing_offgrid_host_ms"], 4.0)

    def test_violations_are_summed_because_any_of_them_invalidates(self):
        derived = ant_verify.derive({"channels": [
            self.channel(violations={"count": 2, "first": []}),
            self.channel(channel=1, violations={"count": 3, "first": []}),
        ]})
        self.assertEqual(derived["accumulator_violations"], 5)

    def test_unexplained_loss_comes_from_the_accounting_block(self):
        derived = ant_verify.derive({
            "channels": [self.channel()],
            "accounting": {"missing": 4, "radio_fails": 1, "unaccounted": 3,
                           "allowed_unaccounted": 2, "verdict": "",
                           "pass": False},
        })
        self.assertEqual(derived["unexplained_loss"], 3)

    def test_a_wildcard_channel_is_labelled_with_the_device_it_heard(self):
        # The configured device number is 0 (any); the one that turned up is
        # the answer to "which sensor is this figure about".
        derived = ant_verify.derive({
            "channels": [self.channel(device_number=None)],
            "identities": {"0": {"device_number": 4660, "device_type": 11}},
        })
        self.assertEqual(derived["per_channel"]["0"]["device_number"], 4660)


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class ReacquireFromIntervals(unittest.TestCase):
    """T2: reacquire_s = max(gap) - D, on synthetic interval lists only - no
    hardware and no capture needed to exercise this arithmetic."""

    def test_the_worst_gap_minus_the_dropout_is_the_reacquire_time(self):
        # A 4 Hz stream (0.25 s period) with a 10 s staged dropout: the
        # dropout itself plus 0.6 s before the receiver saw the next packet.
        intervals = [0.25, 0.26, 0.24, 10.6, 0.25, 0.25]
        self.assertAlmostEqual(
            ant_verify.reacquire_from_intervals(intervals, 10.0), 0.6)

    def test_no_intervals_is_none_not_a_negative_number(self):
        # A channel that heard at most one packet has no gap to measure.
        self.assertIsNone(ant_verify.reacquire_from_intervals([], 10.0))

    def test_it_is_the_max_gap_not_the_first_or_last(self):
        # No search for "the" dropout gap by position - the widest gap in the
        # whole run is taken to be the staged one, wherever it lands.
        intervals = [0.25, 12.0, 0.25, 0.25, 0.25]
        self.assertAlmostEqual(
            ant_verify.reacquire_from_intervals(intervals, 10.0), 2.0)

    def test_a_negative_result_is_not_clamped(self):
        # If the worst gap is smaller than the staged dropout - a wrong -D
        # given on the command line, or a channel that never actually
        # dropped - the arithmetic says so rather than hiding it behind a
        # floor of zero, which would silently mask the mismatch.
        intervals = [0.25, 0.26, 0.24]
        self.assertAlmostEqual(
            ant_verify.reacquire_from_intervals(intervals, 10.0), -9.74)


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class DropoutMode(unittest.TestCase):
    """--expect-dropout SECONDS, exercised through ChannelAnalyzer directly:
    expected_packets is reduced by the dropout, TTFP is never set by the
    analyser itself, and a reopen retransmit is excluded from the exact-loss
    disqualifier."""

    def make(self, dropout_s=10.0):
        spec = ap.PROFILES["power"]
        return ant_verify.ChannelAnalyzer(
            "power", spec["device_type"], spec["period"], None, None, 2.105,
            dropout_s=dropout_s)

    def test_dropout_seconds_reduces_expected_packets(self):
        analyzer = self.make(dropout_s=10.0)
        period_s = analyzer.period_s
        # 41 packets one period apart, i.e. ~10 s of real elapsed time with
        # nothing missing, plus the dropout is charged separately below via
        # first_t/last_t bookkeeping - simplest is to feed evenly spaced
        # packets and confirm expected_packets is smaller than the naive
        # elapsed/period+1 would give.
        t = 0.0
        payload = bytes([0x10, 0, 0, 0, 0, 0, 0, 0])
        for _ in range(41):
            analyzer.feed(t, payload)
            t += period_s
        summary = analyzer.summary(100.0, 10.0, None)
        elapsed = summary["elapsed_s"]
        naive_expected = (elapsed / period_s) + 1.0
        self.assertLess(summary["expected_packets"], naive_expected)
        self.assertAlmostEqual(
            naive_expected - summary["expected_packets"],
            10.0 / period_s, places=6)

    def test_time_to_first_packet_defaults_to_none(self):
        # Only main() sets this, from t_open/t_listen it alone has. An
        # analyser built directly - as every test here and ant_sens.py's
        # measure_rung() do - never sets it, dropout mode or not.
        analyzer = self.make(dropout_s=10.0)
        self.assertIsNone(analyzer.time_to_first_packet_s)
        summary = analyzer.summary(100.0, 10.0, None)
        self.assertIsNone(summary["time_to_first_packet_s"])


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class TheDerivedBlockFitsTheBaselineSchema(unittest.TestCase):
    """What this tool emits is what archive/benchmarks/ has to accept.

    The `derived` block beside a recorded run used to be typed out of the
    report by hand. Now that the tool emits it, the two shapes have to agree
    or the convenience becomes a second transcription step in the other
    direction.
    """

    @classmethod
    def setUpClass(cls):
        with open(SCHEMA_PATH, encoding="utf-8") as handle:
            schema = json.load(handle)
        cls.schema = schema
        cls.derived_schema = (
            schema["$defs"]["radio_run"]["properties"]["derived"])

    def live_derived(self) -> dict:
        """A derived block as a LIVE run produces one.

        Replay cannot stand in here: it has no channel events, so
        `unexplained_loss` is null, and the schema requires an integer -
        correctly, since a baseline whose holes were never accounted for is
        not a baseline. So the accounting block is supplied the way listen()
        would have supplied it.
        """
        result = replay("--channel", "0", "--device-number", str(DEVICE_A))
        result["accounting"] = {"missing": 1, "radio_fails": 1,
                                "unaccounted": 0, "allowed_unaccounted": 2,
                                "verdict": "", "pass": True}
        return ant_verify.derive(result)

    def test_it_validates_against_the_baseline_schema(self):
        errors = ant_ab.validate(self.live_derived(), self.derived_schema,
                                 root=self.schema)
        self.assertEqual(errors, [])

    def test_the_schema_admits_the_per_channel_block(self):
        # additionalProperties is false on `derived`, so this is the check
        # that says a multi-channel run can be recorded at all.
        self.assertIn("per_channel", self.derived_schema["properties"])

    def test_a_gate_reads_the_emitted_block_without_transcription(self):
        # The end of the chain: ant_verify.py's own output, dropped into a
        # radio_runs entry, read by ant_ab.py's loss gate.
        derived = self.live_derived()
        base = ant_ab.Baseline("x.json", {"radio_runs": [
            {"profile": "power", "seconds": 300, "channels": 1,
             "verify": {}, "derived": derived}]})
        value, _run = base.worst("loss_exact_pct", min_seconds=300)
        self.assertAlmostEqual(value, derived["loss_exact_pct"])


def fec_trainer_page(event_count: int, cadence_rpm: int | None,
                     acc_power_w: int, inst_power_w: int | None,
                     trainer_status: int = 0, state: int = ap.FEC_STATE_IN_USE
                     ) -> bytes:
    """FE-C page 25, packed as radiant_profile_fec_encode_trainer() packs it.

    ant_pages has a decoder for this page and no encoder; the C encoder is
    the reference, so the packing is restated here rather than invented.
    """
    inst = ap.FEC_INVALID_INST_POWER if inst_power_w is None else inst_power_w
    return bytes([
        ap.PAGE_FEC_TRAINER,
        event_count & 0xFF,
        ap.INVALID_U8 if cadence_rpm is None else cadence_rpm,
        acc_power_w & 0xFF, (acc_power_w >> 8) & 0xFF,
        inst & 0xFF,
        ((inst >> 8) & 0x0F) | ((trainer_status & 0x0F) << 4),
        (state & 0x07) << 4,
    ])


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class FitnessEquipmentIsNotBicyclePower(unittest.TestCase):
    """FE-C (0x11) and SDM (0x7C) pages are not bicycle power pages.

    Their page numbers collide with bicycle power's 0x10/0x11/0x12, and until
    2026-11-07 the analyser routed them by page number alone. A treadmill's
    page 0x10 was read as a standard power page: the CONSTANT equipment-type
    byte became the event count (a false "sensor liveness" FAIL), the
    speed/heart-rate bytes became accumulators (a false "accumulator
    continuity" FAIL) and the result printed as 13843 W. Any run with an FE-C
    channel was therefore reported FAILED whatever the link did.
    """

    SPEED_MM_S = 2500

    def analyzer(self, device_type: int, period: int):
        return ant_verify.ChannelAnalyzer("fe", device_type, period, None,
                                          None, 2.105)

    def feed_all(self, analyzer, payloads):
        t = 0.0
        for payload in payloads:
            analyzer.feed(t, payload)
            t += analyzer.period_s
        return analyzer.summary(100.0, 10.0, None)

    def assert_no_false_fail(self, summary):
        for check in summary["checks"]:
            if check["name"] in ("sensor liveness", "accumulator continuity"):
                self.assertTrue(check["pass"], check)
        self.assertEqual(summary["violations"]["count"], 0,
                         summary["violations"]["first"])

    def test_a_treadmill_reports_speed_and_no_bike_power(self):
        payloads = []
        for i in range(100):
            if i % 32 == 30:
                payloads.append(ap.encode_common_80(1, 2, 3))
            elif i % 32 == 31:
                payloads.append(ap.encode_common_81(1, 2))
            elif i % 4 == 2:
                # A changing incline: read as wheel torque, it is an
                # accumulator advancing with no new event.
                payloads.append(ap.encode_fec_settings(
                    None, 100 + 10 * i, None, ap.FEC_STATE_IN_USE))
            elif i % 4 == 3:
                payloads.append(ap.encode_fec_treadmill(
                    80, 0, 0, ap.FEC_STATE_IN_USE))
            else:
                payloads.append(ap.encode_fec_general(
                    ap.FEC_TYPE_TREADMILL, elapsed_time_qs=i,
                    distance_m=i // 2, speed_mm_s=self.SPEED_MM_S,
                    heart_rate=None, state=ap.FEC_STATE_IN_USE))
        summary = self.feed_all(
            self.analyzer(ap.FEC_DEVICE_TYPE, ap.FEC_PERIOD), payloads)

        self.assertIsNone(summary["power"])
        self.assertIsNone(summary["cadence"])
        self.assert_no_false_fail(summary)
        self.assertIsNotNone(summary["speed_mps"])
        self.assertAlmostEqual(summary["speed_mps"]["mean"],
                               self.SPEED_MM_S / 1000.0)

    def test_an_invalid_speed_is_not_a_sample(self):
        payloads = [ap.encode_fec_general(
            ap.FEC_TYPE_TREADMILL, i, i, None, None, ap.FEC_STATE_READY)
            for i in range(10)]
        summary = self.feed_all(
            self.analyzer(ap.FEC_DEVICE_TYPE, ap.FEC_PERIOD), payloads)
        self.assertIsNone(summary["speed_mps"])

    def test_a_trainer_reports_page_25_power_and_cadence(self):
        payloads = []
        acc = 0
        for i in range(40):
            if i % 2 == 0:
                payloads.append(ap.encode_fec_general(
                    ap.FEC_TYPE_TRAINER, i, i, 8000, None,
                    ap.FEC_STATE_IN_USE))
            else:
                acc += 200
                payloads.append(fec_trainer_page(i, 90, acc, 200))
        # The sentinels: neither gives a sample.
        payloads.append(fec_trainer_page(41, None, acc, None))
        summary = self.feed_all(
            self.analyzer(ap.FEC_DEVICE_TYPE, ap.FEC_PERIOD), payloads)

        self.assertEqual(summary["power"]["n"], 20)
        self.assertEqual(summary["power"]["min"], 200.0)
        self.assertEqual(summary["power"]["max"], 200.0)
        self.assertEqual(summary["cadence"]["n"], 20)
        self.assertEqual(summary["cadence"]["mean"], 90.0)
        self.assertAlmostEqual(summary["speed_mps"]["mean"], 8.0)
        self.assert_no_false_fail(summary)

    def test_an_sdm_page_16_is_not_a_power_page(self):
        payloads = [ap.encode_sdm_summary(i * 3, i * 512) for i in range(20)]
        summary = self.feed_all(
            self.analyzer(ap.SDM_DEVICE_TYPE, ap.SDM_PERIOD), payloads)
        self.assertIsNone(summary["power"])
        self.assertIsNone(summary["cadence"])
        self.assert_no_false_fail(summary)


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class ExactLossWording(unittest.TestCase):
    """TODO.md Security 14: FE-C has no exact-loss source, and saying its
    counter 'stood still' is false."""

    def entry(self, device_type, exact=None, pairs=40, still=1):
        return {"device_type": device_type, "loss_exact_pct": exact,
                "exact_missed": 1, "exact_sent": 100, "exact_scope": "page",
                "exact_pairs": pairs, "exact_still": still}

    def test_a_profile_with_no_source_says_so(self):
        for device_type in (ap.FEC_DEVICE_TYPE, ap.HRM_DEVICE_TYPE):
            text = ant_verify.exact_loss_text(self.entry(device_type))
            self.assertEqual(text, "no exact-loss source for this profile")

    def test_a_power_channel_with_a_frozen_counter_still_says_stood_still(self):
        text = ant_verify.exact_loss_text(self.entry(ap.BPWR_DEVICE_TYPE))
        self.assertIn("stood still", text)
        self.assertNotIn("no exact-loss source", text)

    def test_a_power_channel_that_never_stood_still_does_not_say_so(self):
        # A 3 s run (under 30 pairs) and a torque-only meter (no page 0x10)
        # both lack a figure with the counter never having stood still.
        short = ant_verify.exact_loss_text(
            self.entry(ap.BPWR_DEVICE_TYPE, pairs=11, still=0))
        self.assertNotIn("stood still", short)
        self.assertIn("11 event-counter pair(s)", short)
        torque_only = ant_verify.exact_loss_text(
            self.entry(ap.BPWR_DEVICE_TYPE, pairs=0, still=0))
        self.assertNotIn("stood still", torque_only)
        self.assertIn("torque-only", torque_only)

    def power_wording(self, payloads):
        analyzer = ant_verify.ChannelAnalyzer(
            "power", ap.BPWR_DEVICE_TYPE, 8182, None, None, 2.105)
        for i, payload in enumerate(payloads):
            analyzer.feed(i * 0.25, payload)
        summary = analyzer.summary(100.0, 10.0, None)
        entry = ant_verify.derive(
            {"channels": [summary], "identities": {}})["per_channel"]["power"]
        return ant_verify.exact_loss_text(entry)

    def test_the_real_analyser_words_short_torque_only_and_frozen_runs(self):
        short = [ap.encode_power_std(i, 80, i * 100, 100) for i in range(12)]
        self.assertIn("event-counter pair(s)", self.power_wording(short))
        frozen = [ap.encode_power_std(7, 80, i * 100, 100) for i in range(40)]
        self.assertIn("stood still", self.power_wording(frozen))
        torque = [ap.encode_power_torque(0x12, i, i * 10, 80, 1000, 50)
                  for i in range(12)]
        self.assertIn("torque-only", self.power_wording(torque))

    def test_the_tlm_branch_has_its_own_neutral_wording(self):
        text = ant_verify.exact_loss_text(self.entry(ap.RADIANT_TLM_DEVICE_TYPE))
        self.assertIn("too few slot pairs", text)
        self.assertNotIn("stood still", text)
        self.assertNotIn("no exact-loss source", text)

    def test_report_prints_each_wording_on_the_per_channel_lines(self):
        # Through report(), the callsite, not just the helper.
        def ch(profile, number, device_type, **extra):
            e = {"channel": number, "profile": profile,
                 "device_type": device_type,
                 "loss_exact_pct": None, "exact_missed": None,
                 "exact_sent": None, "exact_scope": None,
                 "exact_pairs": 0, "exact_still": 0}
            e.update(extra)
            return e
        result = {"channels": [], "identities": {}, "derived": {"per_channel": {
            "1": ch("fec", 1, ap.FEC_DEVICE_TYPE),
            "2": ch("power", 2, ap.BPWR_DEVICE_TYPE, exact_pairs=40,
                    exact_still=3),
            "3": ch("tlm", 3, ap.RADIANT_TLM_DEVICE_TYPE,
                    loss_exact_pct=1.0, exact_missed=2, exact_sent=200,
                    exact_scope="slot (upper bound)")}}}
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            ant_verify.report(result)
        text = out.getvalue()
        lines = {l.split()[1]: l for l in text.splitlines()
                 if l.startswith("  channel ")}
        self.assertIn("no exact-loss source for this profile", lines["1"])
        self.assertIn("stood still", lines["2"])
        self.assertIn("slot (upper bound)", lines["3"])
        self.assertIn("UPPER BOUND", text)

    def test_a_figure_is_printed_as_before(self):
        text = ant_verify.exact_loss_text(self.entry(ap.BPWR_DEVICE_TYPE, 1.0))
        self.assertTrue(text.startswith("1.00 % (1 of 100 page message(s)"))

    def test_derive_carries_the_device_type_to_the_report(self):
        result = {"channels": [{"profile": "fec", "channel": 1,
                                "device_type": ap.FEC_DEVICE_TYPE,
                                "packets": 10}], "identities": {}}
        entry = ant_verify.derive(result)["per_channel"]["1"]
        self.assertEqual(entry["device_type"], ap.FEC_DEVICE_TYPE)


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class PooledExactLoss(unittest.TestCase):
    def channel(self, number, scope, missed):
        return {"profile": f"c{number}", "channel": number, "packets": 100,
                "exact_loss": {"scope": scope, "missed": missed, "sent": 100,
                               "loss_pct": float(missed)}}

    def test_an_upper_bound_channel_withholds_the_pooled_gate_figure(self):
        derived = ant_verify.derive({"identities": {}, "channels": [
            self.channel(1, "slot (upper bound)", 6),
            self.channel(2, "slot", 0)]})
        self.assertIsNone(derived["loss_exact_pct"])
        # Each channel keeps its own figure and its label.
        self.assertEqual(derived["per_channel"]["1"]["exact_scope"],
                         "slot (upper bound)")
        self.assertEqual(derived["per_channel"]["2"]["loss_exact_pct"], 0.0)

    def test_exact_channels_still_pool(self):
        derived = ant_verify.derive({"identities": {}, "channels": [
            self.channel(1, "slot", 2), self.channel(2, "slot", 0)]})
        self.assertEqual(derived["loss_exact_pct"], 1.0)


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class SealedTelemetryDescriptor(unittest.TestCase):
    """A 0x60 node's descriptor authentication frame, as the analyser sees it.

    Before it existed the analyser's shape check raised on a sealed set, so a
    sealed node read as a malformed one. Now the set decodes without a key,
    and with the compat key it is judged: authenticated, FAILED, or no key.
    """

    ROOT = bytes.fromhex("2b7e151628aed2a6abf7158809cf4f3c")
    DEVNUM = 0x1234
    EPOCH = 9

    def sealed_frames(self, epoch=EPOCH):
        fields = [ap.TlmField(id=1, type=0x10, page=1, bit_offset=0,
                              width_code=7)]
        d = ap.TlmDescriptor(schema_id=0x05, period=8192, fields=fields,
                             flags=ap.TLM_FLAG_X_AUTH, w_code=ap.TLM_W_CODE_2)
        auth = ap.TlmDescAuth(self.ROOT, self.DEVNUM, self.DEVNUM, epoch)
        return ap.encode_tlm_descriptor(d, auth)

    def run_frames(self, frames, compat):
        analyzer = ant_verify.ChannelAnalyzer(
            "tlm", ap.RADIANT_TLM_DEVICE_TYPE, 8192, None, None, 2.105,
            compat=compat, device_number=self.DEVNUM)
        t = 0.0
        for frame in frames:
            analyzer.feed(t, frame)
            t += analyzer.period_s
        return analyzer.summary(100.0, 10.0, None)

    def check(self, summary, name):
        for check in summary["checks"]:
            if check["name"] == name:
                return check
        return None

    def test_without_a_key_it_decodes_and_says_no_key(self):
        summary = self.run_frames(self.sealed_frames(), None)
        self.assertEqual(summary["telemetry"]["schema_id"], 0x05)
        self.assertEqual(summary["telemetry"]["descriptor_auth"], "no key")
        self.assertIsNone(self.check(summary, "descriptor authenticated"))
        self.assertEqual(summary["violations"]["count"], 0,
                         summary["violations"]["first"])

    def test_with_the_key_it_is_authenticated(self):
        compat = ant_verify.CompatVerifier(self.ROOT, self.EPOCH - 3,
                                           self.DEVNUM)
        summary = self.run_frames(self.sealed_frames(), compat)
        self.assertEqual(summary["telemetry"]["descriptor_auth"],
                         "authenticated")
        self.assertEqual(summary["telemetry"]["descriptor_epoch"], self.EPOCH)
        self.assertTrue(self.check(summary, "descriptor authenticated")["pass"])

    def sealed_data_case(self, flags, page_bytes):
        fields = [ap.TlmField(id=1, type=0x10, page=1, bit_offset=0,
                              width_code=7)]
        d = ap.TlmDescriptor(schema_id=0x05, period=8192, fields=fields,
                             flags=flags, w_code=(ap.TLM_W_CODE_2
                                                  if flags & ap.TLM_FLAG_X_AUTH else 0))
        auth = ap.TlmDescAuth(self.ROOT, self.DEVNUM, self.DEVNUM, self.EPOCH)
        frames = ap.encode_tlm_descriptor(d, auth) + [page_bytes]
        compat = ant_verify.CompatVerifier(self.ROOT, self.EPOCH - 3,
                                           self.DEVNUM)
        return self.run_frames(frames, compat)

    def test_an_unauthenticated_data_page_under_x_auth_is_counted_not_decoded(self):
        # Reproduced 2026-11-07: a valid X_AUTH descriptor, then an arbitrary
        # page, was decoded as 4660 with 0 violations.
        summary = self.sealed_data_case(
            ap.TLM_FLAG_X_AUTH, bytes([0x01, 0x05, 0x12, 0x34, 0, 0, 0, 0]))
        self.assertEqual(summary["telemetry"]["descriptor_auth"],
                         "authenticated")
        self.assertEqual(summary["telemetry"]["data_pages_decoded"], 0)
        self.assertEqual(summary["telemetry"]["data_pages_sealed"], 1)
        self.assertEqual(summary["violations"]["count"], 0,
                         summary["violations"]["first"])

    def test_sealed_pages_still_count_their_slots(self):
        # Byte [1] is in the clear: five sealed pages with a gap are five
        # counted pages, four pairs, one slot missing.
        fields = [ap.TlmField(id=1, type=0x10, page=1, bit_offset=0,
                              width_code=7)]
        d = ap.TlmDescriptor(schema_id=0x05, period=8192, fields=fields,
                             flags=ap.TLM_FLAG_X_AUTH, w_code=ap.TLM_W_CODE_2)
        auth = ap.TlmDescAuth(self.ROOT, self.DEVNUM, self.DEVNUM, self.EPOCH)
        pages = [bytes([0x01, c, 0x12, 0x34, 0, 0, 0, 0])
                 for c in (5, 6, 7, 9, 10)]
        compat = ant_verify.CompatVerifier(self.ROOT, self.EPOCH - 3,
                                           self.DEVNUM)
        summary = self.run_frames(ap.encode_tlm_descriptor(d, auth) + pages,
                                  compat)
        tlm = summary["telemetry"]
        self.assertEqual(tlm["data_pages_sealed"], 5)
        self.assertEqual(tlm["data_pages_decoded"], 0)
        self.assertEqual(tlm["slot_pairs"], 4)

    def test_x_conf_ciphertext_is_counted_not_decoded(self):
        # Ciphertext of the value 100 used to decode as 6579.
        summary = self.sealed_data_case(
            ap.TLM_FLAG_X_CONF, bytes([0x01, 0x05, 0x19, 0xB3, 0, 0, 0, 0]))
        self.assertEqual(summary["telemetry"]["descriptor_auth"],
                         "authenticated")
        self.assertEqual(summary["telemetry"]["data_pages_decoded"], 0)
        self.assertEqual(summary["telemetry"]["data_pages_sealed"], 1)

    def test_an_altered_frame_fails(self):
        frames = self.sealed_frames()
        frames[2] = frames[2][:7] + bytes([frames[2][7] ^ 0x08])  # offset
        compat = ant_verify.CompatVerifier(self.ROOT, self.EPOCH,
                                           self.DEVNUM)
        summary = self.run_frames(frames, compat)
        self.assertEqual(summary["telemetry"]["descriptor_auth"], "FAILED")
        self.assertFalse(self.check(summary, "descriptor authenticated")
                         ["pass"])

    def plain_frames(self):
        # The sealed schema's id and field, every transform bit gone: what a
        # peer without the key can send.
        fields = [ap.TlmField(id=1, type=0x10, page=1, bit_offset=0,
                              width_code=7)]
        return ap.encode_tlm_descriptor(
            ap.TlmDescriptor(schema_id=0x05, period=8192, fields=fields))

    def test_with_the_key_a_plain_swap_is_refused(self):
        # Security review 2026-11-22: a genuine sealed set verifies, then a
        # plain set with the same schema id arrives, then a genuine page. It
        # used to be decoded against the plain schema with 0 violations.
        compat = ant_verify.CompatVerifier(self.ROOT, self.EPOCH - 3,
                                           self.DEVNUM)
        page = bytes([0x01, 0x05, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC])
        summary = self.run_frames(self.sealed_frames() + self.plain_frames()
                                  + [page], compat)
        tlm = summary["telemetry"]
        self.assertEqual(tlm["schema_id"], 0x05)
        self.assertEqual(tlm["descriptor_auth"], ant_verify.DESC_PLAIN)
        self.assertEqual(tlm["data_pages_decoded"], 0)
        self.assertGreaterEqual(summary["violations"]["count"], 2)
        self.assertIn("PLAIN", summary["violations"]["first"][0])
        self.assertFalse(self.check(summary, "descriptor authenticated")
                         ["pass"])

    def test_with_the_key_a_plain_set_alone_is_refused(self):
        compat = ant_verify.CompatVerifier(self.ROOT, self.EPOCH - 3,
                                           self.DEVNUM)
        page = bytes([0x01, 0x05, 0x12, 0x34, 0, 0, 0, 0])
        summary = self.run_frames(self.plain_frames() + [page], compat)
        self.assertEqual(summary["telemetry"]["descriptor_auth"],
                         ant_verify.DESC_PLAIN)
        self.assertEqual(summary["telemetry"]["data_pages_decoded"], 0)

    def test_without_a_key_a_plain_set_still_decodes(self):
        # The plain node's path stays open: no key, nothing to hold it to.
        page = bytes([0x01, 0x05, 0x12, 0x34, 0, 0, 0, 0])
        summary = self.run_frames(self.plain_frames() + [page], None)
        self.assertIsNone(summary["telemetry"]["descriptor_auth"])
        self.assertEqual(summary["telemetry"]["data_pages_decoded"], 1)
        self.assertEqual(summary["violations"]["count"], 0,
                         summary["violations"]["first"])


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class TestCompatTierIILateWindow(unittest.TestCase):
    """A tag due on message 119 or 120 is owed past them (radiant_sec_compat.c,
    COMPAT_WIN_EXTRA): a window may hold N-1, N or N+1 covered messages."""

    ROOT = bytes(range(16))
    EPOCH = 7
    DEVNUM = 0x3A17
    N = 8

    def verdict(self, covered_count: int) -> str:
        v = ant_verify.CompatVerifier(self.ROOT, self.EPOCH, self.DEVNUM,
                                      window=self.N)
        msgs = [bytes([0x04, i, 0, 0, 0, 0, 0, 0])
                for i in range(covered_count)]
        for m in msgs:
            v.feed(m)
        try:
            tag = ant_verify.rc.compat_tier2_tag(
                v.k_auth, self.EPOCH, self.DEVNUM, 0, msgs, late=True)
        except ValueError:
            tag = bytes(6)      # no honest sender builds a window this size
        return v.feed(ant_verify.ap.encode_compat_attest_tier2(0, tag))

    def test_n_minus_1_n_and_n_plus_1_covered_messages_verify(self):
        for covered in (self.N - 1, self.N, self.N + 1):
            with self.subTest(covered=covered):
                self.assertEqual(self.verdict(covered),
                                 ant_verify.ATTEST_VERIFIED)

    def test_a_window_outside_that_range_is_lost_not_verified(self):
        for covered in (self.N - 2, self.N + 2):
            with self.subTest(covered=covered):
                self.assertEqual(self.verdict(covered),
                                 ant_verify.ATTEST_LOST)


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class TestCompatTierIIReplayFloor(unittest.TestCase):
    """Tier II's replay floor and its 32-bit window index (radiant_sec_compat.c
    rx_t2_last, review 2026-11-13 item 8)."""

    ROOT = bytes(range(16))
    EPOCH = 7
    DEVNUM = 0x3A17
    N = 8

    def window(self, v, index: int) -> list:
        """One window's covered messages and tag page, as the sensor sends it."""
        msgs = [bytes([0x04, i, index & 0xFF, 0, 0, 0, 0, 0])
                for i in range(self.N - 1)]
        tag = ant_verify.rc.compat_tier2_tag(v.k_auth, self.EPOCH, self.DEVNUM,
                                             index, msgs)
        return msgs + [ant_verify.ap.encode_compat_attest_tier2(index, tag)]

    @staticmethod
    def feed(v, frames: list) -> str:
        out = None
        for f in frames:
            out = v.feed(f)
        return out

    def test_a_replayed_window_is_refused_and_counted(self):
        v = ant_verify.CompatVerifier(self.ROOT, self.EPOCH, self.DEVNUM,
                                      window=self.N)
        recorded = self.window(v, 0)
        self.assertEqual(self.feed(v, recorded), ant_verify.ATTEST_VERIFIED)
        for i in range(1, 4):
            self.assertEqual(self.feed(v, self.window(v, i)),
                             ant_verify.ATTEST_VERIFIED)
        self.assertEqual(self.feed(v, recorded), ant_verify.ATTEST_UNVERIFIED)
        tier2 = v.summary()["tier_ii"]
        self.assertEqual(tier2["replays"], 1)
        self.assertEqual(tier2["verified"], 4)
        # The stream carries on past the refusal.
        self.assertEqual(self.feed(v, self.window(v, 4)),
                         ant_verify.ATTEST_VERIFIED)

    def test_the_index_past_65535_reaches_the_nonce(self):
        rc = ant_verify.rc
        k_auth = rc.derive_keys(self.ROOT, self.EPOCH,
                                self.DEVNUM)[rc.LABEL_AUTH]
        msgs = [bytes(8)] * (self.N - 1)
        self.assertNotEqual(
            rc.compat_tier2_tag(k_auth, self.EPOCH, self.DEVNUM, 0x10005, msgs),
            rc.compat_tier2_tag(k_auth, self.EPOCH, self.DEVNUM, 0x00005, msgs))
        block = rc.compat_nonce_block(self.EPOCH, self.DEVNUM, 0x12345678,
                                      rc.COMPAT_SUBTYPE_TIER_II)
        self.assertEqual(block[6:8], bytes([0x78, 0x56]))
        self.assertEqual(block[10:12], bytes([0x34, 0x12]))
        self.assertEqual(block[12:], bytes(4))

    def test_a_window_past_65535_verifies_and_its_replay_does_not(self):
        v = ant_verify.CompatVerifier(self.ROOT, self.EPOCH, self.DEVNUM,
                                      window=self.N)
        v.t2_next = 0x10000      # it has followed the stream this far
        recorded = self.window(v, 0x10000)
        self.assertEqual(self.feed(v, recorded), ant_verify.ATTEST_VERIFIED)
        self.assertEqual(self.feed(v, self.window(v, 0x10001)),
                         ant_verify.ATTEST_VERIFIED)
        self.assertEqual(self.feed(v, recorded), ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(v.summary()["tier_ii"]["replays"], 1)


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class TestCompatTierIIBoundedWindow(unittest.TestCase):
    """The receive window is bounded and absent with Tier II off, and only a
    VERIFIED window moves the index reconstruction baseline, as
    radiant_sec_compat.c rx_absorb() and rx_tier2()."""

    ROOT = bytes(range(16))
    EPOCH = 7
    DEVNUM = 0x3A17
    N = 8

    def verifier(self, window=N, period_s=None):
        v = ant_verify.CompatVerifier(self.ROOT, self.EPOCH, self.DEVNUM,
                                      window=window, period_s=period_s)
        # A sender that already claimed compat (its beacon was heard), so a
        # forged first page is a failure: TestCompatForeignPages covers the
        # unclaimed case.
        v.claimed = True
        return v

    def window(self, v, index: int, covered: int | None = None,
               forge: bool = False) -> list:
        """One window's covered messages and tag page. `covered` short of
        N-1 sends only that many; `forge` breaks the tag."""
        msgs = [bytes([0x04, i, index & 0xFF, 0, 0, 0, 0, 0])
                for i in range(self.N - 1)]
        tag = ant_verify.rc.compat_tier2_tag(v.k_auth, self.EPOCH, self.DEVNUM,
                                             index, msgs)
        if forge:
            tag = bytes([tag[0] ^ 1]) + tag[1:]
        sent = msgs if covered is None else msgs[:covered]
        return sent + [ant_verify.ap.encode_compat_attest_tier2(index, tag)]

    @staticmethod
    def feed(v, frames: list, t: float = 0.0) -> str:
        out = None
        for f in frames:
            out = v.feed(f, t)
        return out

    def tier1_page(self, v, counter: int) -> bytes:
        tag = ant_verify.rc.compat_tier1_tag(v.k_auth, self.EPOCH,
                                             self.DEVNUM, counter)
        return ant_verify.ap.encode_compat_attest_tier1(counter, tag)

    def test_nothing_is_buffered_with_tier_ii_off(self):
        v = self.verifier(window=None)
        outcomes = []
        for i in range(5000):
            if i % 100 == 0:
                outcomes.append(v.feed(self.tier1_page(v, i // 100)))
            else:
                v.feed(bytes([0x04, i & 0xFF, 0, 0, 0, 0, 0, 0]))
        self.assertEqual(v.pending, [])
        self.assertEqual(outcomes, [ant_verify.ATTEST_VERIFIED] * 50)
        self.assertEqual(v.summary()["tier_i"]["verified"], 50)

    def test_the_buffer_is_bounded_and_a_tag_page_resets_it(self):
        v = self.verifier()
        for i in range(10 * self.N):
            v.feed(bytes([0x04, i & 0xFF, 0, 0, 0, 0, 0, 0]))
        self.assertEqual(len(v.pending),
                         self.N - 1 + ant_verify.COMPAT_WIN_EXTRA)
        self.assertEqual(len(v.pending), self.N + 1)
        self.assertTrue(v.pending_overflow)
        # The over-long window is LOST, and closes.
        self.assertEqual(self.feed(v, self.window(v, 0)[-1:]),
                         ant_verify.ATTEST_LOST)
        self.assertEqual(v.pending, [])
        self.assertFalse(v.pending_overflow)
        self.assertEqual(self.feed(v, self.window(v, 1)),
                         ant_verify.ATTEST_VERIFIED)

    def _does_not_steer(self, rejected, outcome: str):
        v = self.verifier()
        for i in range(4):
            self.assertEqual(self.feed(v, self.window(v, i)),
                             ant_verify.ATTEST_VERIFIED)
        self.assertEqual(self.feed(v, rejected(v)), outcome)
        self.assertEqual(v.t2_next, 4)
        # Across the low byte's wrap and well past it.
        for i in range(4, 301):
            with self.subTest(window=i):
                self.assertEqual(self.feed(v, self.window(v, i)),
                                 ant_verify.ATTEST_VERIFIED)

    def test_a_forged_tag_does_not_steer_reconstruction(self):
        # Low byte 134 against expected 4: resolved as 134, and on the old
        # code genuine window 4 then resolved to 260 and every window after
        # it failed.
        self._does_not_steer(lambda v: self.window(v, 4 + 130, forge=True),
                             ant_verify.ATTEST_UNVERIFIED)

    def test_an_incomplete_window_does_not_steer_reconstruction(self):
        self._does_not_steer(
            lambda v: self.window(v, 4 + 130, covered=self.N - 3),
            ant_verify.ATTEST_LOST)

    def test_reconstruction_recovers_after_an_outage(self):
        period_s = 0.25
        v = self.verifier(period_s=period_s)
        span = self.N * period_s
        self.assertEqual(self.feed(v, self.window(v, 0), 0.0),
                         ant_verify.ATTEST_VERIFIED)
        # 300 windows' time with nothing heard; 300 & 0xFF is 44, which the
        # last verified window alone would resolve to 44.
        self.assertEqual(self.feed(v, self.window(v, 300), 300 * span),
                         ant_verify.ATTEST_VERIFIED)
        self.assertEqual(v.t2_floor, 300)
        self.assertEqual(self.feed(v, self.window(v, 301), 301 * span),
                         ant_verify.ATTEST_VERIFIED)

    def test_an_incomplete_first_window_before_the_rollover(self):
        # Review 2026-12-04: capture opens on an incomplete window 255. With
        # the seed left at 0, window 256 (low byte 0) resolved to 0 and every
        # window after it failed.
        v = self.verifier()
        self.assertEqual(self.feed(v, self.window(v, 255, covered=1)),
                         ant_verify.ATTEST_LOST)
        for i in range(256, 261):
            with self.subTest(window=i):
                self.assertEqual(self.feed(v, self.window(v, i)),
                                 ant_verify.ATTEST_VERIFIED)
        self.assertEqual(v.t2_floor, 260)

    def test_a_forged_first_page_does_not_block_the_seed(self):
        # Before the lock the observed window is only a candidate: a forged
        # low byte 134 makes it 256 for genuine window 0, and the seed, whose
        # tag matches, still wins.
        v = self.verifier()
        self.assertEqual(self.feed(v, self.window(v, 134, forge=True)),
                         ant_verify.ATTEST_UNVERIFIED)
        for i in range(0, 5):
            with self.subTest(window=i):
                self.assertEqual(self.feed(v, self.window(v, i)),
                                 ant_verify.ATTEST_VERIFIED)
        self.assertEqual(v.t2_floor, 4)

    def test_loss_counts_the_gap_between_verified_windows(self):
        v = self.verifier()
        for i in (0, 1, 5):
            self.assertEqual(self.feed(v, self.window(v, i)),
                             ant_verify.ATTEST_VERIFIED)
        self.assertEqual(v.summary()["tier_ii"]["lost"], 3)


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class TestCompatTierIAuthenticatedFloor(unittest.TestCase):
    """Tier I's replay floor moves only on a VERIFIED page, as rx_t1_last in
    radiant_sec_compat.c rx_tier1() (review 2026-11-17 item 6). Arrival
    counts (lost, replays) are diagnostics and never move it."""

    ROOT = bytes(range(16))
    EPOCH = 7
    DEVNUM = 0x3A17

    def setUp(self):
        self.v = ant_verify.CompatVerifier(self.ROOT, self.EPOCH, self.DEVNUM)
        # Claimed, as in TestCompatTierIIBoundedWindow.verifier().
        self.v.claimed = True

    def genuine(self, counter: int) -> bytes:
        tag = ant_verify.rc.compat_tier1_tag(self.v.k_auth, self.EPOCH,
                                             self.DEVNUM, counter)
        return ant_verify.ap.encode_compat_attest_tier1(counter, tag)

    def forged(self, counter: int) -> bytes:
        good = self.genuine(counter)
        return good[:-1] + bytes([good[-1] ^ 0x01])

    def test_a_bad_tag_leaves_the_floor_and_the_next_page_verifies(self):
        self.assertEqual(self.v.feed(self.genuine(5)),
                         ant_verify.ATTEST_VERIFIED)
        self.assertEqual(self.v.feed(self.forged(40)),
                         ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(self.v.feed(self.genuine(6)),
                         ant_verify.ATTEST_VERIFIED)
        tier1 = self.v.summary()["tier_i"]
        self.assertEqual(tier1["verified"], 2)
        self.assertEqual(tier1["unverified"], 1)
        self.assertEqual(tier1["replays"], 0)

    def test_a_bad_tag_on_first_contact_sets_no_floor(self):
        self.assertEqual(self.v.feed(self.forged(0xFFF0)),
                         ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(self.v.feed(self.genuine(6)),
                         ant_verify.ATTEST_VERIFIED)
        self.assertEqual(self.v.summary()["tier_i"]["replays"], 0)

    def test_a_replay_is_still_refused_after_a_bad_tag(self):
        recorded = self.genuine(5)
        self.assertEqual(self.v.feed(recorded), ant_verify.ATTEST_VERIFIED)
        # Above the floor, so it reaches the tag check (one below the floor
        # is itself refused as a replay before the tag, as the firmware does).
        self.assertEqual(self.v.feed(self.forged(9)),
                         ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(self.v.feed(recorded), ant_verify.ATTEST_UNVERIFIED)
        tier1 = self.v.summary()["tier_i"]
        self.assertEqual(tier1["replays"], 1)
        self.assertEqual(tier1["verified"], 1)

    def lost_after(self, pages: list) -> int:
        for page in pages:
            self.v.feed(page)
        return self.v.summary()["tier_i"]["lost"]

    def test_a_forged_page_counts_no_loss(self):
        # Genuine 5, forged 9, genuine 6..10: nothing was lost.
        pages = [self.genuine(5), self.forged(9)]
        pages += [self.genuine(c) for c in range(6, 11)]
        self.assertEqual(self.lost_after(pages), 0)

    def test_a_forged_far_counter_counts_no_loss(self):
        pages = [self.genuine(5), self.forged(60000), self.genuine(6)]
        self.assertEqual(self.lost_after(pages), 0)

    def test_a_gap_behind_a_forged_page_counts_once(self):
        # Genuine 5, forged 9, genuine 6, genuine 10: 7, 8 and 9 are lost
        # (9 arrived, but not with a valid tag), and only once.
        pages = [self.genuine(5), self.forged(9), self.genuine(6),
                 self.genuine(10)]
        self.assertEqual(self.lost_after(pages), 3)

    def announcement(self, counter: int) -> tuple[bytes, bytes]:
        """Frames A and B as the firmware sends them in interval `counter`."""
        ap, rc = ant_verify.ap, ant_verify.rc
        frame_a = ap.encode_compat_announce_a(ap.CompatAnnounce(
            target_device_type=ap.RADIANT_TLM_DEVICE_TYPE,
            target_device_number=0x9C41, target_period=8182,
            reason=ap.COMPAT_REASON_COMMAND, countdown=8))
        epoch = self.EPOCH + (counter >> 16)
        k_auth = rc.derive_keys(self.ROOT, epoch, self.DEVNUM)[rc.LABEL_AUTH]
        tag = rc.compat_announce_tag(k_auth, epoch, self.DEVNUM,
                                     counter & 0xFFFF, frame_a)
        return frame_a, ap.encode_compat_announce_b(tag)

    def test_an_announcement_verifies_without_its_intervals_page(self):
        # T = 20 s, page 5 heard at 100 s. Each row is an announcement whose
        # own interval's Tier I page was lost or had not been sent yet.
        for start, at, counter in ((5, 119.9, 6), (5, 121.0, 6),
                                   (5, 125.0, 6), (5, 165.0, 8),
                                   (0xFFFF, 125.0, 0x10000)):
            with self.subTest(at=at, counter=counter):
                self.setUp()
                self.v.feed(self.genuine(start), 100.0)
                frame_a, frame_b = self.announcement(counter)
                self.v.feed(frame_a, at)
                self.assertEqual(self.v.feed(frame_b, at),
                                 ant_verify.ATTEST_VERIFIED)
                self.assertEqual(self.v.wraps, 0)

    def test_an_old_or_early_announcement_is_refused(self):
        # At 169 s the sensor is in 8 or 9: the host does not know where in
        # its interval page 5 was sent.
        for counter in (5, 7, 10):
            with self.subTest(counter=counter):
                self.setUp()
                self.v.feed(self.genuine(5), 100.0)
                frame_a, frame_b = self.announcement(counter)
                self.v.feed(frame_a, 169.0)
                self.assertEqual(self.v.feed(frame_b, 169.0),
                                 ant_verify.ATTEST_UNVERIFIED)

    def test_an_announcement_with_no_frame_a_is_not_checked(self):
        self.v.feed(self.genuine(5))
        self.assertIsNone(self.v.feed(self.announcement(5)[1]))
        self.assertEqual(self.v.summary()["announce"],
                         {"verified": 0, "unverified": 0, "unchecked": 1})

    def test_an_earlier_copys_frame_a_is_not_checked_against(self):
        # Two copies of one announcement, a frame A and its B every 32
        # messages; the countdown differs, so the tags do too. Frame A of the
        # first copy leaves at message 0. Its own B comes 8 to 11 messages
        # later; the second copy's B at least 38.
        ap, rc = ant_verify.ap, ant_verify.rc
        period = 8070 / 32768
        frame_a, frame_b = self.announcement(5)
        later = frame_a[:7] + bytes([frame_a[7] - 4])
        later_b = ap.encode_compat_announce_b(rc.compat_announce_tag(
            self.v.k_auth, self.EPOCH, self.DEVNUM, 5, later))
        for messages, tag, outcome, counts in (
                (8, frame_b, ant_verify.ATTEST_VERIFIED, (1, 0, 0)),
                (11, frame_b, ant_verify.ATTEST_VERIFIED, (1, 0, 0)),
                (11, later_b, ant_verify.ATTEST_UNVERIFIED, (0, 1, 0)),
                (38, later_b, None, (0, 0, 1)),
                (40, later_b, None, (0, 0, 1))):
            with self.subTest(messages=messages, outcome=outcome):
                self.setUp()
                self.v.period_s = period
                self.v.feed(self.genuine(5), 100.0)
                self.v.feed(frame_a, 101.0)
                self.assertEqual(
                    self.v.feed(tag, 101.0 + messages * period), outcome)
                self.assertEqual(
                    tuple(self.v.summary()["announce"].values()), counts)

    def test_an_announcement_binds_to_the_last_authenticated_counter(self):
        # The firmware tags and checks an announcement at the counter its
        # anchor gives, and only a VERIFIED Tier I page moves the anchor; a
        # forged page between must not move the host's counter either.
        self.assertEqual(self.v.feed(self.genuine(5)),
                         ant_verify.ATTEST_VERIFIED)
        self.assertEqual(self.v.feed(self.forged(9)),
                         ant_verify.ATTEST_UNVERIFIED)
        ap, rc = ant_verify.ap, ant_verify.rc
        frame_a = ap.encode_compat_announce_a(ap.CompatAnnounce(
            target_device_type=ap.RADIANT_TLM_DEVICE_TYPE,
            target_device_number=0x9C41, target_period=8182,
            reason=ap.COMPAT_REASON_COMMAND, countdown=8))
        tag = rc.compat_announce_tag(self.v.k_auth, self.EPOCH, self.DEVNUM,
                                     5, frame_a)
        self.assertIsNone(self.v.feed(frame_a))
        self.assertEqual(self.v.feed(ap.encode_compat_announce_b(tag)),
                         ant_verify.ATTEST_VERIFIED)

    def test_no_announcement_verifies_before_a_tier_i_page_does(self):
        self.v.feed(self.forged(5))
        ap, rc = ant_verify.ap, ant_verify.rc
        frame_a = ap.encode_compat_announce_a(ap.CompatAnnounce(
            target_device_type=ap.RADIANT_TLM_DEVICE_TYPE,
            target_device_number=0x9C41, target_period=8182,
            reason=ap.COMPAT_REASON_COMMAND, countdown=8))
        tag = rc.compat_announce_tag(self.v.k_auth, self.EPOCH, self.DEVNUM,
                                     5, frame_a)
        self.v.feed(frame_a)
        # Not checked, since the counter is unknown: not a forgery either.
        self.assertIsNone(self.v.feed(ap.encode_compat_announce_b(tag)))
        self.assertEqual(self.v.summary()["announce"],
                         {"verified": 0, "unverified": 0, "unchecked": 1})


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class TestCompatForeignPages(unittest.TestCase):
    """Another vendor's pages on the attestation numbers are not failures.

    A Garmin HRM-Pro (device type 0x78) sends HR pages 0x71 and 0x72 of its
    own (docs/radiant-security-compat.md section 11.8). Before the sender has
    claimed compat - a beacon frame 0 with this key's hint, or a verified page
    - a failed attestation page is counted in `foreign` and judged as nothing,
    as radiant_sec_compat.c does. After the claim it is a failure again.
    """

    ROOT = bytes(range(16))
    EPOCH = 7
    DEVNUM = 42347
    # The HRM-Pro's 0x72 as captured (and toggled), and its 0x71's first four
    # bytes with an HR shared tail standing in for the rest.
    GARMIN = [bytes.fromhex(h) for h in (
        "0aff0000fb960f52", "720149" "20fb960f52",
        "f2014920fb960f52", "710100ff309a1052", "f10100ff309a1052",
        "04010000309a1052")]
    ATTEST = 4

    def feed_garmin(self, v) -> list:
        return [v.feed(p, 0.25 * i) for i, p in enumerate(self.GARMIN)]

    def test_garmin_pages_are_foreign_not_failures(self):
        for window in (None, 8):
            with self.subTest(window=window):
                v = ant_verify.CompatVerifier(self.ROOT, self.EPOCH,
                                              self.DEVNUM, window=window,
                                              period_s=8070 / 32768)
                outcomes = self.feed_garmin(v)
                self.assertNotIn(ant_verify.ATTEST_UNVERIFIED, outcomes)
                summary = v.summary()
                # With a window, a Tier II page closing a short window is
                # LOST (nothing to check), not a tag failure, here as ever.
                self.assertEqual(summary["foreign"],
                                 self.ATTEST if window is None else 2)
                self.assertFalse(summary["claimed"])
                self.assertEqual(summary["tier_i"]["unverified"], 0)
                self.assertEqual(summary["tier_ii"]["unverified"], 0)
                # Still not verified: attestation was expected and none came.
                self.assertEqual(summary["verdict"],
                                 ant_verify.ATTEST_UNVERIFIED)
                self.assertNotEqual(summary["reason"],
                                    ant_verify.REASON_FAILED)

    def test_after_a_beacon_claim_the_same_pages_fail(self):
        v = ant_verify.CompatVerifier(self.ROOT, self.EPOCH, self.DEVNUM)
        wrong = bytes(b ^ 0xFF for b in v.expected_hint)
        v.feed(ant_verify.ap.encode_compat_beacon(
            ant_verify.ap.CompatBeacon(key_group_hint=wrong))[0])
        self.assertFalse(v.claimed)
        v.feed(ant_verify.ap.encode_compat_beacon(
            ant_verify.ap.CompatBeacon(key_group_hint=v.expected_hint))[0])
        self.assertTrue(v.claimed)
        outcomes = self.feed_garmin(v)
        self.assertEqual(outcomes.count(ant_verify.ATTEST_UNVERIFIED),
                         self.ATTEST)
        summary = v.summary()
        self.assertEqual(summary["foreign"], 0)
        self.assertEqual(summary["reason"], ant_verify.REASON_FAILED)

    def test_foreign_tier2_pages_leave_loss_and_observation_alone(self):
        # Another vendor's full window with a tag that cannot verify: foreign,
        # and nothing else. Pages at window indices 3 and 17 used to add 13
        # lost windows between them (and move the observation the next page
        # resolves against) before being classified (review 2026-12-11).
        n = 8
        v = ant_verify.CompatVerifier(self.ROOT, self.EPOCH, self.DEVNUM,
                                      window=n, period_s=8070 / 32768)
        for i, index in enumerate((3, 17)):
            for k in range(n - 1):
                v.feed(bytes([0x04, k, 0, 0, 0, 0, 0, 0]), 1.0 * i)
            self.assertIsNone(v.feed(ant_verify.ap.encode_compat_attest_tier2(
                index, bytes(6)), 1.0 * i))
        summary = v.summary()
        self.assertEqual(summary["foreign"], 2)
        self.assertEqual(summary["tier_ii"]["lost"], 0)
        self.assertEqual(summary["tier_ii"]["unverified"], 0)
        self.assertIsNone(v.last_window_index)
        self.assertIsNone(v.t2_last_seen_t)
        # The genuine sender's first window still verifies, with no loss
        # charged for the foreign pages before it.
        msgs = [bytes([0x04, k, 1, 0, 0, 0, 0, 0]) for k in range(n - 1)]
        for m in msgs:
            v.feed(m, 3.0)
        tag = ant_verify.rc.compat_tier2_tag(v.k_auth, self.EPOCH, self.DEVNUM,
                                             0, msgs, late=True)
        self.assertEqual(v.feed(ant_verify.ap.encode_compat_attest_tier2(
            0, tag), 3.0), ant_verify.ATTEST_VERIFIED)
        self.assertEqual(v.summary()["tier_ii"]["lost"], 0)


class TestCompatTierICounterWrap(unittest.TestCase):
    """The 16-bit Tier I counter wraps after 65536 intervals and the wrap
    advances the epoch by 1 on both sides (docs/radiant-security.md 3.5). As
    radiant_sec_compat.c rx_tier1(): the on-air bits resolve to the full
    counter (resolve_low(), span 0x10000), the floor compare is on the full
    counter, and a counter with more wraps is checked under
    K_auth = KDF(root, "auth", base_epoch + wraps, base_devnum) with
    base_epoch + wraps in the nonce, moved in only if its tag matches."""

    ROOT = bytes(range(16))
    EPOCH = 7
    DEVNUM = 0x3A17
    N = 8

    def setUp(self):
        self.v = ant_verify.CompatVerifier(self.ROOT, self.EPOCH, self.DEVNUM,
                                           window=self.N)

    def k_auth(self, epoch: int) -> bytes:
        rc = ant_verify.rc
        return rc.derive_keys(self.ROOT, epoch, self.DEVNUM)[rc.LABEL_AUTH]

    def genuine(self, full: int) -> bytes:
        """The page the sensor sends at full counter `full`: the low 16 bits
        on the air and in the nonce, the epoch advanced by full >> 16."""
        epoch = self.EPOCH + (full >> 16)
        tag = ant_verify.rc.compat_tier1_tag(self.k_auth(epoch), epoch,
                                             self.DEVNUM, full & 0xFFFF)
        return ant_verify.ap.encode_compat_attest_tier1(full & 0xFFFF, tag)

    def forged(self, full: int) -> bytes:
        good = self.genuine(full)
        return good[:-1] + bytes([good[-1] ^ 0x01])

    def test_the_wrap_verifies_under_the_next_epoch_key(self):
        for full in (0xFFFE, 0xFFFF, 0x10000, 0x10001):
            with self.subTest(full=hex(full)):
                self.assertEqual(self.v.feed(self.genuine(full)),
                                 ant_verify.ATTEST_VERIFIED)
        tier1 = self.v.summary()["tier_i"]
        self.assertEqual(tier1["verified"], 4)
        self.assertEqual(tier1["unverified"], 0)
        self.assertEqual(tier1["replays"], 0)
        self.assertEqual(tier1["lost"], 0)
        self.assertEqual(self.v.wraps, 1)
        self.assertEqual(self.v.k_auth, self.k_auth(self.EPOCH + 1))

    def test_loss_across_the_wrap_is_counted_on_the_full_counter(self):
        self.v.feed(self.genuine(0xFFFD))
        self.assertEqual(self.v.feed(self.genuine(0x10003)),
                         ant_verify.ATTEST_VERIFIED)
        # 0xFFFE, 0xFFFF, 0x10000, 0x10001, 0x10002.
        self.assertEqual(self.v.summary()["tier_i"]["lost"], 5)

    def test_a_page_from_before_the_wrap_is_a_replay_after_it(self):
        recorded = self.genuine(0xFFFF)
        self.v.feed(self.genuine(0xFFFE))
        self.v.feed(recorded)
        self.v.feed(self.genuine(0x10001))
        self.assertEqual(self.v.feed(recorded), ant_verify.ATTEST_UNVERIFIED)
        tier1 = self.v.summary()["tier_i"]
        self.assertEqual(tier1["replays"], 1)
        self.assertEqual(tier1["verified"], 3)

    def test_an_old_epoch_page_above_the_floors_low_bits_does_not_verify(self):
        # Recorded at 0x0005 in the base epoch. After the wrap its low bits are
        # above the floor's, so it resolves to 0x10005 in the next epoch, and
        # a tag made under the old epoch's key and nonce cannot match there.
        recorded = self.genuine(0x0005)
        self.v.feed(self.genuine(0xFFFF))
        self.v.feed(self.genuine(0x10001))
        self.assertEqual(self.v.feed(recorded), ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(self.v.summary()["tier_i"]["verified"], 2)
        # ...and the genuine page that counter belongs to still verifies.
        self.assertEqual(self.v.feed(self.genuine(0x10005)),
                         ant_verify.ATTEST_VERIFIED)

    def test_a_forged_wrap_moves_neither_the_epoch_nor_the_floor(self):
        self.v.feed(self.genuine(0xFFFF))
        self.assertEqual(self.v.feed(self.forged(0x10000)),
                         ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(self.v.wraps, 0)
        self.assertEqual(self.v.k_auth, self.k_auth(self.EPOCH))
        self.assertEqual(self.v.feed(self.genuine(0x10000)),
                         ant_verify.ATTEST_VERIFIED)
        self.assertEqual(self.v.wraps, 1)

    def test_first_contact_takes_the_counter_within_the_held_epoch(self):
        # As rx_tier1()'s first try: unlocked, the on-air bits are the counter
        # within the epoch the receiver holds, wraps 0.
        v = ant_verify.CompatVerifier(self.ROOT, self.EPOCH + 1, self.DEVNUM)
        self.assertEqual(v.feed(self.genuine(0x10002)),
                         ant_verify.ATTEST_VERIFIED)
        self.assertEqual(v.wraps, 0)

    def test_an_announcement_after_the_wrap_uses_the_next_epoch(self):
        self.v.feed(self.genuine(0xFFFF))
        self.v.feed(self.genuine(0x10002))
        ap, rc = ant_verify.ap, ant_verify.rc
        frame_a = ap.encode_compat_announce_a(ap.CompatAnnounce(
            target_device_type=ap.RADIANT_TLM_DEVICE_TYPE,
            target_device_number=0x9C41, target_period=8182,
            reason=ap.COMPAT_REASON_COMMAND, countdown=8))
        epoch = self.EPOCH + 1
        tag = rc.compat_announce_tag(self.k_auth(epoch), epoch, self.DEVNUM,
                                     0x0002, frame_a)
        self.assertIsNone(self.v.feed(frame_a))
        self.assertEqual(self.v.feed(ap.encode_compat_announce_b(tag)),
                         ant_verify.ATTEST_VERIFIED)

    def test_a_tier_ii_window_after_the_wrap_uses_the_next_epoch(self):
        # rx_tier2() tags under c->epoch, which the wrap has advanced.
        self.v.feed(self.genuine(0xFFFF))
        self.v.feed(self.genuine(0x10000))
        self.v.pending = []
        msgs = [bytes([0x04, i, 0, 0, 0, 0, 0, 0]) for i in range(self.N - 1)]
        epoch = self.EPOCH + 1
        tag = ant_verify.rc.compat_tier2_tag(self.k_auth(epoch), epoch,
                                             self.DEVNUM, 0, msgs)
        for m in msgs:
            self.v.feed(m)
        self.assertEqual(
            self.v.feed(ant_verify.ap.encode_compat_attest_tier2(0, tag)),
            ant_verify.ATTEST_VERIFIED)


# The key, epoch and sender pinned in radiant/tests/src/test_profile_compat.c,
# which wrote vectors/compat-hr.antcap (Tier I every 20 s, Tier II off).
COMPAT_HR = os.path.join(HERE, "vectors", "compat-hr.antcap")
COMPAT_ROOT = bytes(range(16))
COMPAT_EPOCH = 7
COMPAT_DEVNUM = 0x2C41
COMPAT_KEY_ARGS = ("--compat-key", COMPAT_ROOT.hex(),
                   "--epoch", str(COMPAT_EPOCH))


def run_main(*extra: str, path: str) -> tuple[int, dict]:
    """replay() that also keeps main()'s exit status."""
    argv = ["ant_verify.py", "--replay", path, "--json", "-", *extra]
    out, err = io.StringIO(), io.StringIO()
    with (contextlib.redirect_stdout(out), contextlib.redirect_stderr(err),
            unittest.mock.patch.object(sys, "argv", argv)):
        status = ant_verify.main()
    return status, json.loads(out.getvalue())


def attestation_check(summary: dict) -> dict:
    return next(c for c in summary["checks"] if c["name"] == "attestation")


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class TestKeyedWildcard(unittest.TestCase):
    """A keyed wildcard resolves its sender from the extended channel id or
    fails closed - it never falls back to CLEAR (TODO item, 2026-12-02)."""

    PERIOD = 8070

    def setUp(self):
        self.verifier = ant_verify.CompatVerifier(COMPAT_ROOT, COMPAT_EPOCH,
                                                  None)
        self.analyzer = ant_verify.ChannelAnalyzer(
            "heart_rate", ap.HRM_DEVICE_TYPE, self.PERIOD, None, None, 2.105,
            compat=self.verifier)
        self.t = 0.0
        self.counter = 0

    def ident(self, devnum: int = COMPAT_DEVNUM,
              device_type: int = ap.HRM_DEVICE_TYPE) -> dict:
        return {"device_number": devnum, "device_type": device_type}

    def tier1(self, devnum: int = COMPAT_DEVNUM) -> bytes:
        k_auth = ant_verify.rc.derive_keys(
            COMPAT_ROOT, COMPAT_EPOCH, devnum)[ant_verify.rc.LABEL_AUTH]
        tag = ant_verify.rc.compat_tier1_tag(k_auth, COMPAT_EPOCH, devnum,
                                             self.counter)
        self.counter += 1
        return ap.encode_compat_attest_tier1(self.counter - 1, tag)

    @staticmethod
    def data() -> bytes:
        return ap.encode_hr_default(event_time=0, beat_count=0,
                                    computed_hr=120, toggle=False)

    def feed(self, payload: bytes, fields: dict | None) -> None:
        self.analyzer.feed(self.t, payload, fields)
        self.t += self.PERIOD / 32768

    def attestation(self) -> dict:
        return self.analyzer.summary(100.0, 10.0, None)["attestation"]

    def test_the_first_identified_payload_binds_and_verifies(self):
        self.feed(self.data(), {})               # no channel id: refused
        self.feed(self.tier1(), self.ident())    # binds here, and verifies
        for _ in range(4):
            self.feed(self.data(), self.ident())
        att = self.attestation()
        self.assertEqual(att["verdict"], ant_verify.ATTEST_VERIFIED)
        self.assertIsNone(att["reason"])
        self.assertTrue(att["fresh"])
        self.assertEqual(att["sender"]["device_number"], COMPAT_DEVNUM)
        self.assertEqual(att["sender"]["unattributed"], 1)
        self.assertEqual(att["tier_i"]["verified"], 1)
        # The unattributed payload contributed no page and no sample.
        self.assertEqual(sum(self.analyzer.pages.values()), 5)
        self.assertEqual(self.analyzer.packets, 6)

    def test_the_report_names_unchecked_announcements(self):
        frame_b = ap.encode_compat_announce_b(bytes(6))
        self.feed(self.tier1(), self.ident())
        for unchecked in (0, 2):
            with self.subTest(unchecked=unchecked):
                for _ in range(unchecked):
                    self.feed(frame_b, self.ident())    # no frame A heard
                summary = self.analyzer.summary(100.0, 10.0, None)
                self.assertEqual(summary["attestation"]["verdict"],
                                 ant_verify.ATTEST_VERIFIED)
                out = io.StringIO()
                with contextlib.redirect_stdout(out):
                    ant_verify.report({"channels": [summary]})
                lines = [line for line in out.getvalue().splitlines()
                         if "announcements:" in line]
                self.assertEqual(len(lines), 1 if unchecked else 0)
                if unchecked:
                    self.assertIn("2 not checked", lines[0])

    def test_a_payload_without_an_extended_id_is_unattributed(self):
        self.feed(self.tier1(), self.ident())
        before = sum(self.analyzer.pages.values())
        self.feed(self.data(), None)
        self.feed(self.data(), {"rssi_dbm": -60})
        # The wrong device type is not this channel's sender either.
        self.feed(self.data(), self.ident(device_type=ap.BPWR_DEVICE_TYPE))
        self.assertEqual(sum(self.analyzer.pages.values()), before)
        att = self.attestation()
        self.assertEqual(att["sender"]["unattributed"], 3)
        self.assertEqual(att["verdict"], ant_verify.ATTEST_VERIFIED)

    def test_a_sender_change_is_unverified(self):
        self.feed(self.tier1(), self.ident())
        self.feed(self.data(), self.ident())
        # The wildcard reacquired another sensor, which attests genuinely
        # under its own device number: still refused.
        self.counter = 0
        self.feed(self.tier1(COMPAT_DEVNUM + 1), self.ident(COMPAT_DEVNUM + 1))
        self.feed(self.data(), self.ident(COMPAT_DEVNUM + 1))
        att = self.attestation()
        self.assertEqual(att["verdict"], ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(att["reason"], ant_verify.REASON_SENDER_CHANGED)
        self.assertEqual(att["sender"]["changes"], 2)
        self.assertEqual(att["sender"]["other_senders"], [COMPAT_DEVNUM + 1])
        self.assertEqual(att["tier_i"]["verified"], 1)
        self.assertFalse(attestation_check(
            self.analyzer.summary(100.0, 10.0, None))["pass"])

    def test_a_run_that_never_resolves_is_unverified_not_clear(self):
        for _ in range(3):
            self.feed(self.tier1(), {})
            self.feed(self.data(), None)
        summary = self.analyzer.summary(100.0, 10.0, None)
        att = summary["attestation"]
        self.assertEqual(att["verdict"], ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(att["reason"], ant_verify.REASON_SENDER_UNRESOLVED)
        self.assertIsNone(att["sender"]["device_number"])
        self.assertEqual(att["sender"]["unattributed"], 6)
        check = attestation_check(summary)
        self.assertFalse(check["pass"])
        self.assertIn("never resolved", check["detail"])


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class TestKeyedReplayOfAnUnresolvedStream(unittest.TestCase):
    """A capture holds no per-packet sender, so a keyed stream recorded as #0
    is a run fault with a non-zero exit, not CLEAR."""

    def test_a_keyed_stream_recorded_as_zero_is_a_fault(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "anon.antcap")
            ap.write_capture(path, [(t, dt, 0, p) for t, dt, _, p
                                    in ap.read_capture(COMPAT_HR)])
            status, result = run_main(*COMPAT_KEY_ARGS, path=path)
            _, keyless = run_main(path=path)
        self.assertNotEqual(status, 0)
        self.assertFalse(result["pass"])
        self.assertTrue(any("#0" in f for f in result["window_faults"]),
                        result.get("window_faults"))
        att = result["channels"][0]["attestation"]
        self.assertEqual(att["verdict"], ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(att["reason"], ant_verify.REASON_SENDER_UNRESOLVED)
        # Without a key the same file stays CLEAR and is no fault.
        self.assertEqual(keyless["channels"][0]["attestation"]["verdict"],
                         ant_verify.ATTEST_CLEAR)
        self.assertNotIn("window_faults", keyless)


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class TestAttestationNeedsFreshEvidence(unittest.TestCase):
    """The verdict needs a recent verified page at the requested tier, as
    radiant_sec_compat_stream_verdict() - and Tier II too when the run asked
    for it with --attest-window."""

    def test_the_compat_hr_vector_still_verifies(self):
        _, result = run_main(*COMPAT_KEY_ARGS, path=COMPAT_HR)
        att = result["channels"][0]["attestation"]
        self.assertEqual(att["verdict"], ant_verify.ATTEST_VERIFIED)
        self.assertTrue(att["fresh"])
        self.assertIsNone(att["reason"])
        self.assertEqual(att["interval_s"],
                         ap.COMPAT_DEFAULT_TIER_I_INTERVAL_S)

    def trimmed(self, tmp: str, after_s: float) -> str:
        """The vector with every Tier I page after `after_s` removed and all
        other traffic kept: the sensor stopped attesting, its data did not."""
        records = [r for r in ap.read_capture(COMPAT_HR)
                   if not (r[3][0] & ap.HR_PAGE_NUMBER_MASK
                           == ap.COMPAT_PAGE_ATTEST_TIER_I and r[0] > after_s)]
        path = os.path.join(tmp, "trimmed.antcap")
        ap.write_capture(path, records)
        return path

    def test_trimming_its_last_tier_i_pages_makes_it_stale(self):
        with tempfile.TemporaryDirectory() as tmp:
            # Last Tier I page at ~40.1 s, last packet at ~89.2 s: > 2 x 20 s.
            status, result = run_main(*COMPAT_KEY_ARGS,
                                      path=self.trimmed(tmp, 41.0))
        att = result["channels"][0]["attestation"]
        self.assertEqual(att["verdict"], ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(att["reason"], ant_verify.REASON_STALE)
        self.assertFalse(att["fresh"])
        # The history is still there: the counters are cumulative.
        self.assertEqual(att["tier_i"]["verified"], 3)
        self.assertEqual(att["tier_i"]["unverified"], 0)
        self.assertNotEqual(status, 0)

    def test_a_longer_attest_interval_keeps_the_trimmed_vector_fresh(self):
        # T is not on the air: the run states it. At T = 30 s the horizon is
        # 60 s and 89.2 - 40.1 is inside it.
        with tempfile.TemporaryDirectory() as tmp:
            _, result = run_main(*COMPAT_KEY_ARGS, "--attest-interval", "30",
                                 path=self.trimmed(tmp, 41.0))
        att = result["channels"][0]["attestation"]
        self.assertEqual(att["verdict"], ant_verify.ATTEST_VERIFIED)

    def test_tier_i_only_under_attest_window_is_unverified(self):
        status, result = run_main(*COMPAT_KEY_ARGS, "--attest-window", "8",
                                  path=COMPAT_HR)
        att = result["channels"][0]["attestation"]
        self.assertEqual(att["tier_ii"]["verified"], 0)
        self.assertGreater(att["tier_i"]["verified"], 0)
        self.assertEqual(att["verdict"], ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(att["reason"], ant_verify.REASON_NO_TIER_II)
        self.assertNotEqual(status, 0)

    def test_tier_i_pages_stop_while_traffic_continues(self):
        v = ant_verify.CompatVerifier(COMPAT_ROOT, COMPAT_EPOCH,
                                      COMPAT_DEVNUM, interval_s=20.0)
        analyzer = ant_verify.ChannelAnalyzer(
            "heart_rate", ap.HRM_DEVICE_TYPE, 8070, None, None, 2.105,
            compat=v)
        tag = ant_verify.rc.compat_tier1_tag(v.k_auth, COMPAT_EPOCH,
                                             COMPAT_DEVNUM, 0)
        analyzer.feed(0.0, ap.encode_compat_attest_tier1(0, tag))
        data = ap.encode_hr_default(event_time=0, beat_count=0,
                                    computed_hr=120, toggle=False)
        analyzer.feed(39.9, data)
        att = analyzer.summary(100.0, 10.0, None)["attestation"]
        self.assertEqual(att["verdict"], ant_verify.ATTEST_VERIFIED)
        analyzer.feed(40.0, data)      # now >= last + 2T: the firmware's edge
        att = analyzer.summary(100.0, 10.0, None)["attestation"]
        self.assertEqual(att["verdict"], ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(att["reason"], ant_verify.REASON_STALE)
        self.assertEqual(att["tier_i"]["verdict"],
                         ant_verify.ATTEST_UNVERIFIED)

    def tier1_page(self, v, counter: int) -> bytes:
        tag = ant_verify.rc.compat_tier1_tag(v.k_auth, COMPAT_EPOCH,
                                             COMPAT_DEVNUM, counter)
        return ap.encode_compat_attest_tier1(counter, tag)

    def window(self, v, n: int, index: int, t: float, lose: int = 0) -> str:
        """One Tier II window at `t`, with `lose` of its messages lost."""
        msgs = [bytes([0x04, i, index & 0xFF, 0, 0, 0, 0, 0])
                for i in range(n - 1)]
        tag = ant_verify.rc.compat_tier2_tag(v.k_auth, COMPAT_EPOCH,
                                             COMPAT_DEVNUM, index, msgs)
        for m in msgs[lose:]:
            v.feed(m, t)
        return v.feed(ap.encode_compat_attest_tier2(index, tag), t)

    def test_tier_ii_needs_no_freshness_while_tier_i_is_fresh(self):
        # As the firmware: with both tiers on, freshness is Tier I's. A
        # window verifies only if at most one of its N messages is lost, so
        # at bench loss the last windows of an honest run are often LOST.
        n, period_s = 32, 8192 / 32768
        v = ant_verify.CompatVerifier(COMPAT_ROOT, COMPAT_EPOCH,
                                      COMPAT_DEVNUM, window=n,
                                      period_s=period_s, interval_s=20.0)
        v.feed(self.tier1_page(v, 0), 0.0)
        v.pending = []
        self.assertEqual(self.window(v, n, 0, 1.0), ant_verify.ATTEST_VERIFIED)
        self.assertEqual(self.window(v, n, 1, 9.0), ant_verify.ATTEST_VERIFIED)
        self.assertEqual(self.window(v, n, 2, 17.0, lose=3),
                         ant_verify.ATTEST_LOST)
        v.feed(self.tier1_page(v, 1), 20.0)
        self.assertEqual(self.window(v, n, 3, 25.0, lose=3),
                         ant_verify.ATTEST_LOST)
        now = 30.0          # 21 s past the last verified window: > 2 x N x P
        self.assertGreater(now - 9.0, 2 * n * period_s)
        self.assertEqual(v.verdict(now), ant_verify.ATTEST_VERIFIED)
        self.assertIsNone(v.reason(now))
        self.assertEqual(v.tier_verdict(2, now), ant_verify.ATTEST_VERIFIED)
        self.assertTrue(v.summary(now)["fresh"])

    def test_fresh_reports_freshness_only(self):
        # A forged page fails the stream; the evidence is still recent.
        v = ant_verify.CompatVerifier(COMPAT_ROOT, COMPAT_EPOCH, COMPAT_DEVNUM)
        v.feed(self.tier1_page(v, 0), 0.0)
        good = self.tier1_page(v, 1)
        v.feed(good[:-1] + bytes([good[-1] ^ 1]), 1.0)
        summary = v.summary(2.0)
        self.assertEqual(summary["verdict"], ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(summary["reason"], ant_verify.REASON_FAILED)
        self.assertTrue(summary["fresh"])
        self.assertFalse(v.summary(40.0)["fresh"])

    def test_no_tier_i_at_all_is_unverified(self):
        v = ant_verify.CompatVerifier(COMPAT_ROOT, COMPAT_EPOCH, COMPAT_DEVNUM)
        v.feed(bytes([0x04, 0, 0, 0, 0, 0, 0, 0]), 5.0)
        self.assertEqual(v.verdict(), ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(v.reason(), ant_verify.REASON_NO_TIER_I)


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class TestFreshnessIsJudgedAtTheEndOfTheRun(unittest.TestCase):
    """A sensor that falls silent must go stale: freshness is judged at the
    end of the listen window or capture, not at the channel's last packet."""

    def analyzer(self):
        v = ant_verify.CompatVerifier(COMPAT_ROOT, COMPAT_EPOCH, COMPAT_DEVNUM,
                                      interval_s=20.0)
        analyzer = ant_verify.ChannelAnalyzer(
            "heart_rate", ap.HRM_DEVICE_TYPE, 8070, None, None, 2.105,
            compat=v)
        tag = ant_verify.rc.compat_tier1_tag(v.k_auth, COMPAT_EPOCH,
                                             COMPAT_DEVNUM, 0)
        analyzer.feed(0.0, ap.encode_compat_attest_tier1(0, tag))
        data = ap.encode_hr_default(event_time=0, beat_count=0,
                                    computed_hr=120, toggle=False)
        t = 0.25
        while t <= 15.0:
            analyzer.feed(t, data)
            t += 0.25
        return analyzer

    def test_silence_until_300_s_is_stale(self):
        att = self.analyzer().summary(100.0, 10.0, None,
                                      now=300.0)["attestation"]
        self.assertEqual(att["verdict"], ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(att["reason"], ant_verify.REASON_STALE)
        self.assertFalse(att["fresh"])
        self.assertEqual(att["now_s"], 300.0)

    def test_without_an_end_time_the_last_packet_is_used(self):
        att = self.analyzer().summary(100.0, 10.0, None)["attestation"]
        self.assertEqual(att["verdict"], ant_verify.ATTEST_VERIFIED)

    def test_a_replay_is_judged_at_the_end_of_the_capture(self):
        # The attested strap stops at 15 s; another sensor runs on to 300 s.
        records = [r for r in ap.read_capture(COMPAT_HR) if r[0] <= 15.0]
        other = ap.encode_hr_default(event_time=0, beat_count=0,
                                     computed_hr=90, toggle=False)
        records += [(float(t), ap.HRM_DEVICE_TYPE, 0x1111, other)
                    for t in range(0, 301, 4)]
        records.sort(key=lambda r: r[0])
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "silent.antcap")
            ap.write_capture(path, records)
            _, result = run_main(*COMPAT_KEY_ARGS, path=path)
        strap = next(c for c in result["channels"]
                     if c["profile"].endswith(f"#{COMPAT_DEVNUM}"))
        att = strap["attestation"]
        self.assertEqual(att["reason"], ant_verify.REASON_STALE)
        self.assertEqual(att["now_s"], 300.0)

    def test_listen_reports_when_it_stopped(self):
        class Silent:
            def next_frame(self, deadline):
                return None
        extra = ant_verify.listen(None, Silent(), {}, 0.2, False, [])
        self.assertGreaterEqual(extra["listen_s"], 0.2)
        self.assertLess(extra["listen_s"], 5.0)


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class TestRecordKeepsEachSender(unittest.TestCase):
    """--record names the sender each payload arrived with, not the last one
    its channel heard."""

    def record(self, device_number: int, senders: list) -> list:
        """main() against a receiver that delivers one heart-rate payload per
        entry of `senders`, None meaning no extended channel id; what
        --record wrote, as (device number, computed heart rate)."""
        frames = []
        for i, sender in enumerate(senders):
            body = bytes([0]) + ap.encode_hr_default(
                event_time=0, beat_count=i, computed_hr=100 + i, toggle=False)
            if sender is not None:
                body += bytes([ant_verify.EXT_FLAG_CHANNEL_ID, sender & 0xFF,
                               sender >> 8, ap.HRM_DEVICE_TYPE, 1])
            frames.append((ant_verify.MESG_BROADCAST_DATA_ID, body))

        class Reader:
            def __init__(self, dev):
                pass

            def next_frame(self, deadline):
                return frames.pop(0) if frames else None

        fakes = {name: unittest.mock.Mock(return_value=True) for name in (
            "open_device", "reset_stack", "enable_extended_messages",
            "command", "open_slave", "wait_for_close", "close_device")}
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "out.antcap")
            argv = ["ant_verify.py", "--profile", "heart-rate",
                    "--device-number", str(device_number), "--seconds", "0.2",
                    "--record", path]
            with (unittest.mock.patch.multiple(ant_verify, FrameReader=Reader,
                                               **fakes),
                  unittest.mock.patch.object(sys, "argv", argv),
                  contextlib.redirect_stdout(io.StringIO())):
                ant_verify.main()
            return [(number, payload[7])
                    for _, _, number, payload in ap.read_capture(path)]

    def test_a_reacquired_wildcard_keeps_both_senders_apart(self):
        self.assertEqual(self.record(0, [0x1111, 0x1111, 0x2222]),
                         [(0x1111, 100), (0x1111, 101), (0x2222, 102)])

    def test_a_wildcard_payload_without_an_id_stays_unattributed(self):
        self.assertEqual(self.record(0, [None, 0x1111]),
                         [(0, 100), (0x1111, 101)])

    def test_a_pinned_channel_names_a_payload_without_an_id(self):
        self.assertEqual(self.record(0x1111, [None, 0x1111]),
                         [(0x1111, 100), (0x1111, 101)])


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class TestAttestIntervalMustBePositive(unittest.TestCase):

    def test_zero_and_negative_are_refused(self):
        for value in ("0", "-5"):
            with self.subTest(value=value), \
                    contextlib.redirect_stderr(io.StringIO()), \
                    self.assertRaises(SystemExit) as caught:
                run_main(*COMPAT_KEY_ARGS, "--attest-interval", value,
                         path=COMPAT_HR)
            self.assertEqual(caught.exception.code, 2)


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class TestNoExtendedIdIsNamed(unittest.TestCase):
    """A keyed wildcard on a receiver that never sends the channel id says
    so plainly, and still keeps every payload out of the analysis."""

    def summary(self, fields):
        v = ant_verify.CompatVerifier(COMPAT_ROOT, COMPAT_EPOCH, None)
        analyzer = ant_verify.ChannelAnalyzer(
            "heart_rate", ap.HRM_DEVICE_TYPE, 8070, None, None, 2.105,
            compat=v)
        data = ap.encode_hr_default(event_time=0, beat_count=0,
                                    computed_hr=120, toggle=False)
        for i in range(8):
            analyzer.feed(i * 0.25, data, fields)
        self.assertEqual(sum(analyzer.pages.values()), 0)
        return analyzer.summary(100.0, 10.0, None)

    def test_the_check_and_the_report_name_the_missing_channel_id(self):
        summary = self.summary({"rssi_dbm": -60})
        self.assertEqual(summary["attestation"]["sender"]["no_channel_id"], 8)
        self.assertIn(ant_verify.NO_CHANNEL_ID_TEXT,
                      attestation_check(summary)["detail"])
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            ant_verify.report({"channels": [summary]})
        self.assertIn(ant_verify.NO_CHANNEL_ID_TEXT, out.getvalue())

    def test_a_wrong_device_type_is_not_called_a_missing_id(self):
        summary = self.summary({"device_number": 7,
                                "device_type": ap.BPWR_DEVICE_TYPE})
        self.assertEqual(summary["attestation"]["sender"]["no_channel_id"], 0)
        self.assertNotIn(ant_verify.NO_CHANNEL_ID_TEXT,
                         attestation_check(summary)["detail"])

    def test_a_refused_extended_messages_command_warns(self):
        class Dev:
            def write(self, *_):
                pass

        class Refuses:
            def next_frame(self, deadline):
                return (ant_verify.MESG_RESPONSE_EVENT_ID,
                        bytes([0, ant_verify.MESG_ANTLIB_CONFIG_ID, 0x28]))
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            ok = ant_verify.enable_extended_messages(Dev(), Refuses())
        self.assertFalse(ok)
        self.assertIn("sender", out.getvalue())


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class TestTierIIOnlySender(unittest.TestCase):
    """A sender with Tier I off: under --attest-window the verdict is judged
    on Tier II alone, as radiant_sec_compat_stream_verdict()'s Tier II-only
    branch. Without the window, or once a Tier I page was seen, it is not."""

    N = 8
    PERIOD_S = 8192 / 32768

    def verifier(self, window: int | None) -> "ant_verify.CompatVerifier":
        return ant_verify.CompatVerifier(COMPAT_ROOT, COMPAT_EPOCH,
                                         COMPAT_DEVNUM, window=window,
                                         period_s=self.PERIOD_S)

    def send_window(self, v, index: int, t: float) -> str:
        msgs = [bytes([0x04, i, index & 0xFF, 0, 0, 0, 0, 0])
                for i in range(self.N - 1)]
        k_auth = ant_verify.rc.derive_keys(
            COMPAT_ROOT, COMPAT_EPOCH, COMPAT_DEVNUM)[ant_verify.rc.LABEL_AUTH]
        tag = ant_verify.rc.compat_tier2_tag(k_auth, COMPAT_EPOCH,
                                             COMPAT_DEVNUM, index, msgs)
        for m in msgs:
            v.feed(m, t)
        return v.feed(ap.encode_compat_attest_tier2(index, tag), t)

    def horizon(self) -> float:
        return ant_verify.STALE_INTERVALS * self.N * self.PERIOD_S

    def test_with_the_window_tier_ii_freshness_alone_decides(self):
        v = self.verifier(self.N)
        self.assertEqual(v.reason(1.0), ant_verify.REASON_NO_TIER_II)
        self.assertEqual(self.send_window(v, 0, 1.0),
                         ant_verify.ATTEST_VERIFIED)
        self.assertEqual(v.verdict(1.0 + self.horizon() - 0.01),
                         ant_verify.ATTEST_VERIFIED)
        self.assertIsNone(v.reason(1.0 + self.horizon() - 0.01))
        self.assertEqual(v.verdict(1.0 + self.horizon()),
                         ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(v.reason(1.0 + self.horizon()),
                         ant_verify.REASON_STALE)

    def test_without_the_window_it_stays_no_tier_i(self):
        v = self.verifier(None)
        self.send_window(v, 0, 1.0)
        self.assertEqual(v.verdict(1.0), ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(v.reason(1.0), ant_verify.REASON_NO_TIER_I)

    def test_once_a_tier_i_page_was_seen_tier_i_freshness_applies(self):
        v = self.verifier(self.N)
        tag = ant_verify.rc.compat_tier1_tag(v.k_auth, COMPAT_EPOCH,
                                             COMPAT_DEVNUM, 0)
        v.feed(ap.encode_compat_attest_tier1(0, tag), 0.0)
        v.pending = []
        late = 2 * v.interval_s + 1.0      # Tier I is stale by now
        self.assertEqual(self.send_window(v, 0, late),
                         ant_verify.ATTEST_VERIFIED)
        self.assertEqual(v.verdict(late), ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(v.reason(late), ant_verify.REASON_STALE)


if __name__ == "__main__":
    unittest.main()
