#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Run the simulator through the verifier on the host, with no radio at all.

Proves the two halves of the closed loop agree: ant_sim.py's sensors are
driven for a simulated quarter of an hour and every packet is fed to
ant_verify.py's analyser, which must find no fault. A later bench fault is
then a fact about the radio/firmware, not these two scripts. Negative cases
matter equally: a stream with packets removed must report loss, and one with
a corrupted accumulator must report a continuity violation.
"""

from __future__ import annotations

import contextlib
import io
import json
import os
import random
import sys
import tempfile
import unittest
import unittest.mock

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])

import ant_pages as ap  # noqa: E402

try:
    import ant_sim
    import ant_verify
except SystemExit:
    # Both exit rather than raise when pyusb is missing; that would otherwise
    # take the whole test run down.
    ant_sim = None
    ant_verify = None

# Long enough that the 16-bit accumulators wrap: crank-torque period wraps
# every ~32 s, torque-frequency tick count every ~9 minutes.
RUN_SECONDS = 900.0
WATTS = 100.0
RPM = 80.0


def build(profile: str, noise: float = 3.0, seed: int = 7):
    rng = random.Random(seed)
    return ant_sim.SENSORS[profile](
        0, 0x3A17, 5,
        ant_sim.Signal(WATTS, noise, rng),
        ant_sim.Signal(RPM, noise, rng))


def analyse(sensor, records) -> dict:
    profile = ant_verify.profile_for(
        sensor.device_type,
        __import__("collections").Counter(
            payload[0] for _, _, _, payload in records))
    analyzer = ant_verify.ChannelAnalyzer(
        profile, sensor.device_type,
        ant_verify.period_for(sensor.device_type, profile),
        WATTS, RPM, 2.105)
    for t, _device_type, _device_number, payload in records:
        analyzer.feed(t, payload)
    return analyzer.summary(ant_verify.DEFAULT_MAX_LOSS_PCT,
                            ant_verify.DEFAULT_JITTER_FACTOR, None)


@unittest.skipIf(ant_sim is None, "pyusb is not installed")
class TestSimulatorPassesVerification(unittest.TestCase):
    def _run(self, profile: str) -> dict:
        sensor = build(profile)
        records = ant_sim.dry_run([sensor], RUN_SECONDS)
        summary = analyse(sensor, records)
        failed = [c for c in summary["checks"] if not c["pass"]]
        self.assertEqual(
            failed, [],
            f"{profile}: " + "; ".join(
                f"{c['name']}: {c['detail']}" for c in failed))
        return summary

    def test_standard_power(self):
        summary = self._run("power")
        # Must actually wrap inside the run, or the wrap goes untested.
        self.assertGreater(summary["accumulator_wraps"].get("acc_power", 0), 0)
        self.assertGreater(summary["accumulator_wraps"].get("event_count", 0), 0)

    def test_torque_pages(self):
        summary = self._run("power-torque")
        self.assertEqual(set(summary["pages"]),
                         {"0x11", "0x12", "0x50", "0x51"})
        for field in ("acc_period(0x11)", "acc_period(0x12)",
                      "acc_torque(0x11)", "acc_torque(0x12)"):
            self.assertGreater(summary["accumulator_wraps"].get(field, 0), 0,
                               f"{field} never wrapped in {RUN_SECONDS:.0f} s")

    def test_torque_frequency_page(self):
        summary = self._run("power-torque-freq")
        self.assertGreater(summary["accumulator_wraps"].get("time_stamp", 0), 0)
        self.assertGreater(summary["accumulator_wraps"].get("torque_ticks", 0),
                           0)

    def test_combined_speed_and_cadence(self):
        summary = self._run("csc")
        # This page has no page numbers, so the histogram must be empty.
        self.assertEqual(summary["pages"], {})
        self.assertIsNotNone(summary["cadence"])
        self.assertGreater(summary["cadence"]["n"], 0)

    def test_heart_rate(self):
        summary = self._run("heart-rate")
        # The heart-rate encoders (main page, five-page rotation, common
        # pages) on the air in one run.
        self.assertEqual(set(summary["pages"]),
                         {"0x00", "0x01", "0x02", "0x03", "0x04", "0x06",
                          "0x50", "0x51"})
        self.assertGreater(summary["heart_rate_bpm"]["n"], 0)
        self.assertAlmostEqual(summary["heart_rate_bpm"]["mean"],
                               ant_sim.DEFAULT_BPM, delta=5.0)
        # Event time wraps every ~64 s at 1/1024 s; a 15-min run should reach it.
        self.assertGreater(summary["accumulator_wraps"].get("hr_event_time", 0),
                           0)
        self.assertGreater(summary["accumulator_wraps"].get("beat_count", 0), 0)

    def test_the_toggle_bit_is_not_part_of_the_heart_rate_page_number(self):
        sensor = build("heart-rate")
        records = ant_sim.dry_run([sensor], 60.0)
        raw = {payload[0] for _, _, _, payload in records}
        # Both states of the toggle appear on the air...
        self.assertTrue(any(byte & 0x80 for byte in raw))
        self.assertTrue(any(not byte & 0x80 for byte in raw))
        # ...and neither is a page number.
        summary = analyse(sensor, records)
        for page in summary["pages"]:
            self.assertLessEqual(int(page, 16), 0x7F)

    def test_a_zero_noise_run_is_exact(self):
        sensor = build("power", noise=0.0)
        records = ant_sim.dry_run([sensor], 120.0)
        summary = analyse(sensor, records)
        self.assertLess(summary["power"]["mean_abs_error"], 0.51)
        self.assertLess(summary["cadence"]["mean_abs_error"], 0.51)


ROOT = bytes(range(16))
EPOCH = 7
DEVNUM = 0x3A17


def build_attested(profile: str, window=None, interval_s: float = 20.0,
                   policy: int = ap.COMPAT_POLICY_NEVER, seed: int = 7):
    sensor = build(profile, seed=seed)
    sensor.compat = ant_sim.CompatAttestation(
        ROOT, EPOCH, sensor.device_number, interval_s=interval_s,
        window=window, policy=policy,
        target_device_number=sensor.device_number ^ 0xA5A5)
    return sensor


def analyse_attested(sensor, records, window=None, key: bytes = ROOT,
                     epoch: int = EPOCH) -> dict:
    profile = ant_verify.profile_for(sensor.device_type, __import__(
        "collections").Counter(payload[0] & (0x7F if sensor.device_type ==
                                             ap.HRM_DEVICE_TYPE else 0xFF)
                               for _, _, _, payload in records))
    verifier = (None if key is None else
                ant_verify.CompatVerifier(key, epoch, sensor.device_number,
                                          window=window))
    analyzer = ant_verify.ChannelAnalyzer(
        profile, sensor.device_type,
        ant_verify.period_for(sensor.device_type, profile),
        WATTS, RPM, 2.105, compat=verifier, expect_bpm=ant_sim.DEFAULT_BPM)
    for t, _device_type, _device_number, payload in records:
        analyzer.feed(t, payload)
    return analyzer.summary(ant_verify.DEFAULT_MAX_LOSS_PCT,
                            ant_verify.DEFAULT_JITTER_FACTOR, None)


@unittest.skipIf(ant_sim is None, "pyusb is not installed")
class TestAttestedStream(unittest.TestCase):
    """The compat layer end to end: sim emits, verifier judges, no radio.

    docs/radiant-security-compat.md section 11. The verifier is told only the key,
    epoch and device number - not interval, schedule, or slot choice - so a
    pass means the two halves agree about bytes, not about intentions.
    """

    def test_a_default_attested_stream_verifies(self):
        sensor = build_attested("power")
        records = ant_sim.dry_run([sensor], RUN_SECONDS)
        summary = analyse_attested(sensor, records)
        failed = [c for c in summary["checks"] if not c["pass"]]
        self.assertEqual(failed, [], "; ".join(
            f"{c['name']}: {c['detail']}" for c in failed))

        attestation = summary["attestation"]
        self.assertEqual(attestation["verdict"], ant_verify.ATTEST_VERIFIED)
        self.assertGreater(attestation["tier_i"]["verified"], 0)
        self.assertEqual(attestation["tier_i"]["unverified"], 0)
        self.assertEqual(attestation["tier_i"]["lost"], 0)
        self.assertEqual(attestation["tier_i"]["verified_of_delivered"], 1.0)
        # Tier II is off by default and must stay off.
        self.assertEqual(attestation["tier_ii"]["verdict"],
                         ant_verify.ATTEST_CLEAR)
        self.assertEqual(attestation["tier_ii"]["verified"], 0)

    def test_the_stream_is_the_same_ant_plus_profile_plus_two_page_numbers(self):
        # Compat pages DISPLACE data pages, so the two streams never carry the
        # same samples at the same instant - hence comparing page-number sets
        # rather than a byte-for-byte diff.
        added = {ap.COMPAT_PAGE_BEACON, ap.COMPAT_PAGE_ATTEST_TIER_I}
        plain = ant_sim.dry_run([build("power")], 300.0)
        attested = ant_sim.dry_run([build_attested("power")], 300.0)

        plain_numbers = {p[0] for _, _, _, p in plain}
        attested_numbers = {p[0] for _, _, _, p in attested}
        self.assertEqual(attested_numbers, plain_numbers | added)
        self.assertEqual(plain_numbers & added, set())

        # A legacy receiver drops what it does not know; every remaining page
        # still decodes as a page of the profile it does know.
        for _, _, _, payload in attested:
            if payload[0] in added:
                continue
            got = ap.decode(payload, ap.BPWR_DEVICE_TYPE)
            self.assertIn(got["page"], plain_numbers)
            self.assertNotIn("raw", got)

    def test_the_default_configuration_spends_about_two_percent_of_slots(self):
        # 0.8% beacon + 1.2% Tier I, vs. the 1.65% ANT+ itself spends on
        # common pages 80/81 - that comparison is the compatibility argument.
        sensor = build_attested("power")
        records = ant_sim.dry_run([sensor], RUN_SECONDS)
        pages = __import__("collections").Counter(
            payload[0] for _, _, _, payload in records)
        total = sum(pages.values())
        beacon = pages[ap.COMPAT_PAGE_BEACON] / total
        tier1 = pages[ap.COMPAT_PAGE_ATTEST_TIER_I] / total
        self.assertAlmostEqual(beacon, 0.008, delta=0.002)
        self.assertAlmostEqual(tier1, 0.012, delta=0.003)
        self.assertLess(beacon + tier1, 0.025)
        common = (pages[ap.PAGE_COMMON_MANUFACTURER]
                  + pages[ap.PAGE_COMMON_PRODUCT]) / total
        self.assertAlmostEqual(common, 0.0165, delta=0.003)

    def test_tier_one_verifies_at_the_delivery_rate_under_heavy_loss(self):
        # The claim the tier exists for: its tag covers no payload, so a
        # packet lost elsewhere costs it nothing. 20% loss (50x bench floor)
        # and every DELIVERED Tier I page still verifies.
        sensor = build_attested("power")
        records = ant_sim.dry_run([sensor], RUN_SECONDS)
        rng = random.Random(11)
        lossy = [r for r in records if rng.random() > 0.20]
        self.assertLess(len(lossy), 0.85 * len(records))

        summary = analyse_attested(sensor, lossy)
        tier1 = summary["attestation"]["tier_i"]
        self.assertGreater(tier1["verified"], 0)
        self.assertEqual(tier1["unverified"], 0)
        self.assertEqual(tier1["verified_of_delivered"], 1.0)
        # Loss is reported as loss, not a failed tag - conflating the two
        # turns a bench floor into an apparent attack.
        self.assertGreater(tier1["lost"], 0)

    def test_a_wrong_key_is_unverified_rather_than_clear(self):
        sensor = build_attested("power")
        records = ant_sim.dry_run([sensor], 300.0)
        summary = analyse_attested(sensor, records, key=bytes(16))
        attestation = summary["attestation"]
        self.assertEqual(attestation["verdict"], ant_verify.ATTEST_UNVERIFIED)
        # The beacon's hint is not this key's, so the sender never claimed
        # compat for this receiver: its pages are foreign, not forgeries
        # (docs/radiant-security-compat.md section 11.8). Still UNVERIFIED,
        # and the stream still fails.
        self.assertGreater(attestation["foreign"], 0)
        self.assertEqual(attestation["tier_i"]["unverified"], 0)
        self.assertEqual(attestation["tier_i"]["verified"], 0)
        self.assertFalse(summary["pass"])

    def test_no_key_is_clear_and_clear_is_not_a_judgement(self):
        sensor = build_attested("power")
        records = ant_sim.dry_run([sensor], 300.0)
        summary = analyse_attested(sensor, records, key=None)
        self.assertEqual(summary["attestation"]["verdict"],
                         ant_verify.ATTEST_CLEAR)
        # A receiver with no key has no opinion, so the stream still passes.
        self.assertTrue(summary["pass"])

    def test_stripping_the_attestation_is_unverified_not_clear(self):
        # Downgrade protection: a naive receiver would fall back to clear
        # after the added pages are stripped; a pinned one must not.
        sensor = build_attested("power")
        records = ant_sim.dry_run([sensor], 300.0)
        stripped = [r for r in records
                    if r[3][0] not in (ap.COMPAT_PAGE_BEACON,
                                       ap.COMPAT_PAGE_ATTEST_TIER_I)]
        summary = analyse_attested(sensor, stripped)
        self.assertEqual(summary["attestation"]["verdict"],
                         ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(summary["attestation"]["tier_i"]["verified"], 0)
        self.assertEqual(summary["attestation"]["beacon_frames"], 0)

    def test_a_replayed_tier_one_page_is_rejected_on_the_counter(self):
        sensor = build_attested("power")
        records = ant_sim.dry_run([sensor], 300.0)
        first = next(r for r in records
                     if r[3][0] == ap.COMPAT_PAGE_ATTEST_TIER_I)
        replayed = list(records) + [(records[-1][0] + 0.25, first[1], first[2],
                                     first[3])]
        summary = analyse_attested(sensor, replayed)
        tier1 = summary["attestation"]["tier_i"]
        self.assertEqual(tier1["replays"], 1)
        self.assertEqual(tier1["unverified"], 1)
        self.assertEqual(summary["attestation"]["verdict"],
                         ant_verify.ATTEST_UNVERIFIED)

    def test_the_beacon_says_what_the_node_will_do(self):
        sensor = build_attested("power", policy=ap.COMPAT_POLICY_COMMAND)
        records = ant_sim.dry_run([sensor], RUN_SECONDS)
        beacon = analyse_attested(sensor, records)["attestation"]["beacon"]
        self.assertIsNotNone(beacon, "no complete beacon set in 15 minutes")
        self.assertEqual(beacon["policy"], ap.COMPAT_POLICY_COMMAND)
        self.assertTrue(beacon["private_available"])
        self.assertEqual(beacon["target_device_type"],
                         ap.RADIANT_TLM_DEVICE_TYPE)
        self.assertEqual(beacon["target_device_number"], DEVNUM ^ 0xA5A5)

    def test_a_never_node_advertises_nowhere_to_go(self):
        sensor = build_attested("power")
        records = ant_sim.dry_run([sensor], RUN_SECONDS)
        summary = analyse_attested(sensor, records)
        beacon = summary["attestation"]["beacon"]
        self.assertEqual(beacon["policy"], ap.COMPAT_POLICY_NEVER)
        self.assertFalse(beacon["private_available"])
        self.assertEqual(beacon["target_device_number"], 0)
        self.assertEqual(beacon["target_period"], 0)
        self.assertEqual(summary["attestation"]["beacon_malformed"], 0)
        self.assertGreater(summary["attestation"]["key_group_hint_matches"], 0)

    def test_the_key_group_hint_is_epoch_derived(self):
        sensor = build_attested("power")
        records = ant_sim.dry_run([sensor], RUN_SECONDS)
        # The same key one epoch later gives a different hint, so the field
        # cannot be a stable tracking identifier.
        matched = analyse_attested(sensor, records)["attestation"]
        stale = analyse_attested(sensor, records, epoch=EPOCH + 1)["attestation"]
        self.assertGreater(matched["key_group_hint_matches"], 0)
        self.assertEqual(stale["key_group_hint_matches"], 0)

    def test_a_faster_interval_costs_proportionally_more_slots(self):
        # T is seconds, decoupled from data rate: halving it doubles the
        # page count and nothing else moves.
        counts = []
        for interval in (20.0, 10.0):
            sensor = build_attested("power", interval_s=interval)
            records = ant_sim.dry_run([sensor], 600.0)
            counts.append(sum(1 for _, _, _, p in records
                              if p[0] == ap.COMPAT_PAGE_ATTEST_TIER_I))
        self.assertAlmostEqual(counts[0], 600 / 20, delta=2)
        self.assertAlmostEqual(counts[1], 600 / 10, delta=2)

    def test_heart_rate_carries_the_same_two_page_numbers(self):
        # Same numbers in every compat profile, so a receiver has one rule.
        sensor = build_attested("heart-rate")
        records = ant_sim.dry_run([sensor], RUN_SECONDS)
        summary = analyse_attested(sensor, records)
        failed = [c for c in summary["checks"] if not c["pass"]]
        self.assertEqual(failed, [], "; ".join(
            f"{c['name']}: {c['detail']}" for c in failed))
        self.assertEqual(summary["attestation"]["verdict"],
                         ant_verify.ATTEST_VERIFIED)
        self.assertIn(f"0x{ap.COMPAT_PAGE_BEACON:02X}", summary["pages"])
        self.assertIn(f"0x{ap.COMPAT_PAGE_ATTEST_TIER_I:02X}",
                      summary["pages"])
        # Every compat page number is 7-bit, so the toggle bit never lifts
        # one outside the namespace a heart-rate receiver can express.
        for page in summary["pages"]:
            self.assertLessEqual(int(page, 16), ap.COMPAT_PAGE_MAX)

    def test_speed_and_cadence_can_never_carry_these_pages(self):
        self.assertNotIn("csc", ant_sim.ATTESTABLE)
        self.assertNotIn(ap.BSC_COMBINED_DEVICE_TYPE, ap.COMPAT_DEVICE_TYPES)
        # Structurally too: its profile overrides the rotation outright, so
        # there is no slot for a compat page even if configured.
        sensor = build("csc")
        sensor.compat = ant_sim.CompatAttestation(ROOT, EPOCH, DEVNUM)
        records = ant_sim.dry_run([sensor], 300.0)
        self.assertEqual(len(records), 300.0 // sensor.period_s)
        self.assertEqual(sensor.compat.beacons_sent, 0)
        self.assertEqual(sensor.compat.tier1_sent, 0)

    def test_an_announcement_is_acted_on_only_after_its_tag_verifies(self):
        # The SWITCH/RETURN path (otherwise written in C8, unexercised until
        # then). Frame B tags frame A's full eight bytes under subtype 0x03
        # and the Tier I counter.
        verifier = ant_verify.CompatVerifier(ROOT, EPOCH, DEVNUM)
        tier1 = ap.encode_compat_attest_tier1(
            5, __import__("radiant_crypto").compat_tier1_tag(
                verifier.k_auth, EPOCH, DEVNUM, 5))
        self.assertEqual(verifier.feed(tier1), ant_verify.ATTEST_VERIFIED)

        frame_a = ap.encode_compat_announce_a(ap.CompatAnnounce(
            target_device_type=ap.RADIANT_TLM_DEVICE_TYPE,
            target_device_number=0x9C41, target_period=8182,
            reason=ap.COMPAT_REASON_COMMAND, countdown=8))
        tag = __import__("radiant_crypto").compat_announce_tag(
            verifier.k_auth, EPOCH, DEVNUM, 5, frame_a)
        self.assertEqual(verifier.feed(frame_a), None)
        self.assertEqual(verifier.feed(ap.encode_compat_announce_b(tag)),
                         ant_verify.ATTEST_VERIFIED)

        # A forged locator under a captured tag is ignored, and counted.
        forged = bytearray(frame_a)
        forged[3] ^= 0xFF
        self.assertEqual(verifier.feed(bytes(forged)), None)
        self.assertEqual(verifier.feed(ap.encode_compat_announce_b(tag)),
                         ant_verify.ATTEST_UNVERIFIED)
        self.assertEqual(verifier.summary()["announce"],
                         {"verified": 1, "unverified": 1, "unchecked": 0})


@unittest.skipIf(ant_sim is None, "pyusb is not installed")
class TestRootKeyOffTheCommandLine(unittest.TestCase):
    """--compat-key - in both tools: a line of standard input, or a prompt
    that does not echo when that is a terminal."""

    KEY = "5a" * 16

    def run_tool(self, tool, *args, line=None, typed=None):
        """main() with `line` waiting on a redirected standard input, or
        `typed` at a terminal's prompt. Returns stdout and stderr."""
        stdin = io.StringIO(line)
        stdin.isatty = lambda: typed is not None
        out, err = io.StringIO(), io.StringIO()
        with (unittest.mock.patch.object(sys, "argv", ["tool", *args]),
              unittest.mock.patch.object(sys, "stdin", stdin),
              unittest.mock.patch("getpass.getpass", return_value=typed),
              contextlib.redirect_stdout(out), contextlib.redirect_stderr(err)):
            tool.main()
        return out.getvalue(), err.getvalue()

    def test_a_piped_and_a_typed_key_agree(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "s.antcap")
            _, err = self.run_tool(
                ant_sim, "--dry-run", "--attest", "--seconds", "60",
                "--record", path, "--compat-key", "-", line=self.KEY + "\n")
            # Git Bash's window is not a terminal to Python: say it echoes.
            self.assertIn("visible", err)
            for typed, verdict in ((self.KEY, ant_verify.ATTEST_VERIFIED),
                                   ("a5" * 16, ant_verify.ATTEST_UNVERIFIED)):
                with self.subTest(typed=typed):
                    out, _ = self.run_tool(
                        ant_verify, "--replay", path, "--json", "-",
                        "--epoch", "1", "--compat-key", "-", typed=typed)
                    channel, = json.loads(out)["channels"]
                    self.assertEqual(channel["attestation"]["verdict"],
                                     verdict)

    def test_a_bad_key_stops_and_is_not_repeated(self):
        for line in ("", "\n", self.KEY[:-1], self.KEY[:-2], self.KEY + "zz"):
            with self.subTest(line=line), \
                    self.assertRaises(SystemExit) as caught:
                # --replay, so that no failure here can reach a real dongle.
                self.run_tool(ant_verify, "--replay", "no-such-file",
                              "--compat-key", "-", line=line)
            self.assertEqual(caught.exception.code,
                             "the root key must be 32 hex digits")


@unittest.skipIf(ant_sim is None, "pyusb is not installed")
class TestTierTwoDataAttestation(unittest.TestCase):
    """The expensive tier, and the reason it is off by default."""

    WINDOW = 8

    def stream(self, seconds: float = 600.0):
        sensor = build_attested("power", window=self.WINDOW)
        return sensor, ant_sim.dry_run([sensor], seconds)

    def test_the_window_index_does_not_roll_over_at_65536(self):
        # The full index reaches the nonce, so window 65536 is not window 0
        # again: the sim keeps counting, as the firmware's tx_msgs / N does.
        sensor = build_attested("power", window=self.WINDOW)
        compat = sensor.compat
        compat.window_index = 0xFFFF
        for _ in range(2):
            compat.pending = [bytes(8)] * (self.WINDOW - 1)
            page = compat.tier2_page()
        self.assertEqual(compat.window_index, 0x10001)
        self.assertEqual(page[1], 0x00)          # low 8 bits on the air
        expected = __import__("radiant_crypto").compat_tier2_tag(
            compat.k_auth, compat.epoch, compat.devnum, 0x10000,
            [bytes(8)] * (self.WINDOW - 1))
        self.assertEqual(page[2:], expected)

    def test_the_windows_verify(self):
        sensor, records = self.stream()
        summary = analyse_attested(sensor, records, window=self.WINDOW)
        tier2 = summary["attestation"]["tier_ii"]
        self.assertGreater(tier2["verified"], 100)
        self.assertEqual(tier2["unverified"], 0)
        self.assertEqual(tier2["lost"], 0)
        self.assertEqual(tier2["verdict"], ant_verify.ATTEST_VERIFIED)
        self.assertEqual(summary["attestation"]["verdict"],
                         ant_verify.ATTEST_VERIFIED)

    def test_it_costs_one_slot_in_n(self):
        sensor, records = self.stream()
        tags = sum(1 for _, _, _, p in records
                   if p[0] == ap.COMPAT_PAGE_ATTEST_TIER_II)
        self.assertAlmostEqual(tags / len(records), 1.0 / self.WINDOW,
                               delta=0.005)

    def test_a_lost_packet_unverifies_a_window_but_not_the_next_one(self):
        # A window CMAC is not self-synchronising, so a dropped packet leaves
        # nothing to check the tag against - LOST, not UNVERIFIED, since the
        # tag never failed; its evidence just never arrived.
        sensor, records = self.stream(300.0)
        victim = next(i for i, r in enumerate(records)
                      if i > 40 and r[3][0] == ap.PAGE_POWER_STANDARD)
        lossy = records[:victim] + records[victim + 1:]
        tier2 = analyse_attested(sensor, lossy,
                                 window=self.WINDOW)["attestation"]["tier_ii"]
        self.assertEqual(tier2["lost"], 1)
        self.assertEqual(tier2["unverified"], 0)
        self.assertGreater(tier2["verified"], 20)

    def test_a_flipped_payload_bit_is_unverified_not_lost(self):
        # The other half: everything arrived, but the tag says the bytes are
        # not the ones that were sent.
        sensor, records = self.stream(300.0)
        victim = next(i for i, r in enumerate(records)
                      if i > 40 and r[3][0] == ap.PAGE_POWER_STANDARD)
        t, device_type, device_number, payload = records[victim]
        corrupt = bytearray(payload)
        corrupt[6] ^= 0x01
        tampered = list(records)
        tampered[victim] = (t, device_type, device_number, bytes(corrupt))
        tier2 = analyse_attested(sensor, tampered,
                                 window=self.WINDOW)["attestation"]["tier_ii"]
        self.assertEqual(tier2["unverified"], 1)
        self.assertEqual(tier2["lost"], 0)

    def test_tier_one_is_unmoved_by_what_breaks_tier_two(self):
        # One lost packet unverifies a whole Tier II window but costs Tier I
        # nothing, since Tier I covers no payload - the reason the two tiers
        # exist separately.
        sensor, records = self.stream(600.0)
        rng = random.Random(3)
        lossy = [r for r in records if rng.random() > 0.10]
        attestation = analyse_attested(sensor, lossy,
                                       window=self.WINDOW)["attestation"]
        self.assertEqual(attestation["tier_i"]["verified_of_delivered"], 1.0)
        self.assertEqual(attestation["tier_i"]["unverified"], 0)
        self.assertGreater(attestation["tier_ii"]["lost"], 10)


@unittest.skipIf(ant_sim is None, "pyusb is not installed")
class TestTelemetryEnvelope(unittest.TestCase):
    """Device type 0x60, end to end on the host with no radio.

    The Python half of Phase E's gate (C half: test_profiles.c, mock radio).
    ant_verify.py is told nothing about ant_sim.py's fields, widths, offsets
    or page layout - it assembles the descriptor set off the stream, decodes
    against it, looks up each accumulating field's instantaneous partner in
    the section 7 vocabulary, and checks one against the other, exactly as a
    real receiver would.
    """

    def _run(self, profile: str, seconds: float = RUN_SECONDS):
        sensor = build(profile)
        records = ant_sim.dry_run([sensor], seconds)
        return sensor, records, analyse(sensor, records)

    def test_the_telemetry_node_passes_every_check(self):
        sensor, records, summary = self._run("telemetry")
        failed = [c for c in summary["checks"] if not c["pass"]]
        self.assertEqual(
            failed, [],
            "; ".join(f"{c['name']}: {c['detail']}" for c in failed))
        self.assertEqual(summary["violations"]["count"], 0,
                         summary["violations"]["first"])

    def test_the_schema_is_recovered_from_the_descriptor_alone(self):
        sensor, records, summary = self._run("telemetry")
        heard = summary["telemetry"]
        self.assertIsNotNone(heard, "no descriptor set was ever assembled")
        self.assertEqual(heard["schema_id"], ant_sim.TelemetrySensor.SCHEMA_ID)
        self.assertEqual(heard["period_ticks"], ap.RADIANT_TLM_PERIOD_DEFAULT)
        self.assertEqual(heard["rf_index"], 57)
        self.assertFalse(heard["sparse"])
        self.assertEqual(heard["schema_changes"], 0)

        # The vocabulary lookup: quantity and unit for each field with no
        # per-node code, which is what makes a bridge mechanical.
        by_id = {f["id"]: f for f in heard["fields"]}
        self.assertEqual(by_id[1]["quantity"], "heart rate")
        self.assertEqual(by_id[1]["unit"], "bpm")
        self.assertEqual(by_id[2]["quantity"], "temperature")
        self.assertEqual(by_id[2]["unit"], "K")
        self.assertEqual(by_id[2]["exponent"], -2)
        self.assertEqual(by_id[3]["quantity"], "energy")
        self.assertTrue(by_id[3]["accumulate"])
        self.assertEqual(by_id[4]["quantity"], "active power")
        self.assertTrue(by_id[4]["signed"])
        self.assertEqual(by_id[4]["bit_offset"], 32)

        # Everything before the first complete descriptor set is counted,
        # not guessed at.
        self.assertGreater(heard["data_pages_decoded"], 3000)
        self.assertLessEqual(heard["data_pages_before_schema"], 6)

    def test_the_interleave_survives_the_round_trip(self):
        sensor, records, summary = self._run("telemetry")
        pages = summary["pages"]
        self.assertEqual(set(pages), {"0x00", "0x01", "0x02", "0x50", "0x51"})
        # 6 descriptor frames + 2 common + 113 data pages per 121-cycle; the
        # descriptor set is CONSECUTIVE, so a mid-stream join waits one cycle.
        cycles = len(records) / ap.RADIANT_TLM_CYCLE
        self.assertAlmostEqual(pages["0x00"] / cycles, 6.0, delta=0.2)
        self.assertAlmostEqual(pages["0x50"] / cycles, 1.0, delta=0.1)
        self.assertAlmostEqual(pages["0x51"] / cycles, 1.0, delta=0.1)

    def test_the_event_counter_wraps_and_is_still_continuous(self):
        sensor, records, summary = self._run("telemetry")
        # 3600 messages at 4 Hz, so the 8-bit counter wraps many times.
        for page in ("0x01", "0x02"):
            self.assertGreater(
                summary["accumulator_wraps"].get(f"counter({page})", 0), 5,
                f"the counter on page {page} never wrapped")
        self.assertEqual(summary["violations"]["count"], 0)

    def test_the_slot_counter_gives_an_exact_loss_figure(self):
        # TODO item 7: byte [1] is the slot index, so a clean stream reads as
        # zero slots missing - descriptor and common slots are counted as
        # heard, not lost.
        _, _, summary = self._run("telemetry")
        exact = summary["exact_loss"]
        self.assertIsNotNone(exact, "no exact figure from a 0x60 node")
        self.assertEqual(exact["scope"], "slot")
        self.assertEqual(summary["telemetry"]["slot_inflated"], 0)
        self.assertEqual(exact["missed"], 0)
        self.assertEqual(summary["telemetry"]["slot_overheard"], 0)
        names = {c["name"] for c in summary["checks"]}
        self.assertIn("loss (exact)", names)

    def test_dropped_slots_are_counted_exactly_whatever_they_carried(self):
        # Every 20th slot lost on the air, data, descriptor or common alike.
        # Loss is delta - 1 - (packets heard in between), so each one between
        # the first and last data page heard is counted, and only those.
        sensor = build("telemetry")
        records = ant_sim.dry_run([sensor], 120.0)
        kept = [r for i, r in enumerate(records) if i % 20 != 7]
        data = [i for i, r in enumerate(records)
                if i % 20 != 7
                and ap.PAGE_TLM_DATA_FIRST <= r[3][0] <= ap.PAGE_TLM_DATA_LAST]
        dropped_inside = sum(1 for i in range(data[0], data[-1])
                             if i % 20 == 7)

        summary = analyse(sensor, kept)
        exact = summary["exact_loss"]
        self.assertIsNotNone(exact)
        self.assertEqual(exact["missed"], dropped_inside)
        # Real loss alone is not an upper bound.
        self.assertEqual(exact["scope"], "slot")
        self.assertEqual(summary["telemetry"]["slot_inflated"], 0)
        self.assertEqual(exact["sent"], data[-1] - data[0])

    def _double_refill(self, at_indices):
        # A host-driven master refilling twice advances the counter for a slot
        # that never goes out: from there on every data counter is one higher,
        # while the packets keep arriving on the same wall-clock slots.
        sensor = build("telemetry")
        records = ant_sim.dry_run([sensor], 120.0)
        shifted, extra = [], 0
        for i, (t, dt_, dn, payload) in enumerate(records):
            if i in at_indices:
                extra += 1
            if (extra and ap.PAGE_TLM_DATA_FIRST <= payload[0]
                    <= ap.PAGE_TLM_DATA_LAST):
                payload = bytes([payload[0], (payload[1] + extra) & 0xFF])                     + payload[2:]
            shifted.append((t, dt_, dn, payload))
        return analyse(sensor, shifted)

    def test_a_double_refill_makes_the_slot_figure_an_upper_bound(self):
        # TODO.md Security 13: the 2026-11-07 review saw 6 lost against 3
        # real. Two phantom slots here, nothing was actually lost.
        summary = self._double_refill({150, 350})
        self.assertEqual(summary["telemetry"]["slot_inflated"], 2)
        exact = summary["exact_loss"]
        self.assertIsNotNone(exact)
        self.assertEqual(exact["scope"], "slot (upper bound)")
        self.assertEqual(exact["missed"], 2)
        detail = next(c["detail"] for c in summary["checks"]
                      if c["name"] == "loss (exact)")
        self.assertIn("UPPER BOUND", detail)

    def _clean_with_timing(self, change):
        sensor = build("telemetry")
        records = [list(r) for r in ant_sim.dry_run([sensor], 120.0)]
        change(records)
        return analyse(sensor, [tuple(r) for r in records])

    def test_a_late_frame_on_a_clean_stream_is_not_an_upper_bound(self):
        # 0.6 of a period late: the NEXT pair looks too short, with nothing lost.
        def late(records):
            records[300][0] += 0.6 * 0.25
        summary = self._clean_with_timing(late)
        self.assertEqual(summary["exact_loss"]["missed"], 0)
        self.assertEqual(summary["telemetry"]["slot_inflated"], 0)
        self.assertEqual(summary["exact_loss"]["scope"], "slot")

    def test_two_frames_sharing_a_timestamp_are_not_an_upper_bound(self):
        def doubled(records):
            records[300][0] = records[299][0]
        summary = self._clean_with_timing(doubled)
        self.assertEqual(summary["exact_loss"]["missed"], 0)
        self.assertEqual(summary["telemetry"]["slot_inflated"], 0)

    def test_a_clean_stream_is_not_labelled_an_upper_bound(self):
        _, _, summary = self._run("telemetry")
        self.assertEqual(summary["telemetry"]["slot_inflated"], 0)
        self.assertEqual(summary["exact_loss"]["scope"], "slot")

    def test_a_counter_that_counts_data_pages_only_gets_no_exact_figure(self):
        # A node from before the rule: byte [1] +1 per DATA page. Common and
        # descriptor slots then make some pairs hear more packets than the
        # delta allows, which is how the figure knows to withhold itself
        # rather than report a negative loss.
        sensor = build("telemetry")
        records = ant_sim.dry_run([sensor], 120.0)
        legacy, n = [], 0
        for t, dt_, dn, payload in records:
            if ap.PAGE_TLM_DATA_FIRST <= payload[0] <= ap.PAGE_TLM_DATA_LAST:
                payload = bytes([payload[0], n & 0xFF]) + payload[2:]
                n += 1
            legacy.append((t, dt_, dn, payload))

        summary = analyse(sensor, legacy)
        self.assertIsNone(summary["exact_loss"])
        self.assertGreater(summary["telemetry"]["slot_overheard"], 0)

    def test_a_corrupted_accumulator_is_caught(self):
        # Jump the energy accumulator on one page-2 packet; the integral check
        # must notice it disagreeing with the instantaneous power beside it.
        sensor = build("telemetry")
        records = ant_sim.dry_run([sensor], 120.0)
        page2 = [i for i, r in enumerate(records) if r[3][0] == 0x02]
        index = page2[len(page2) // 2]
        t, dt_, dn, payload = records[index]
        broken = bytearray(payload)
        broken[2] = (broken[2] + 0x40) & 0xFF     # +2^30 J out of nowhere
        records[index] = (t, dt_, dn, bytes(broken))

        summary = analyse(sensor, records)
        continuity = [c for c in summary["checks"]
                      if c["name"] == "accumulator continuity"][0]
        self.assertFalse(continuity["pass"], continuity["detail"])
        self.assertGreater(summary["violations"]["count"], 0)

    def test_a_corrupted_descriptor_frame_is_refused_not_decoded(self):
        # A descriptor frame that cannot be parsed must leave the schema
        # unknown, not half-applied, or a receiver reports confident nonsense.
        sensor = build("telemetry")
        records = ant_sim.dry_run([sensor], 60.0)
        broken = []
        for t, dt_, dn, payload in records:
            if payload[0] == ap.PAGE_TLM_DESCRIPTOR and payload[1] >> 4 == 0:
                payload = bytes([payload[0], payload[1], 0x84]) + payload[3:]
            broken.append((t, dt_, dn, payload))

        summary = analyse(sensor, broken)
        self.assertIsNone(summary["telemetry"],
                          "a version-8 descriptor must be rejected, not "
                          "decoded under v1 rules (versions 1..7 are "
                          "layout-compatible, 8..15 are not)")
        decoded = [c for c in summary["checks"]
                   if c["name"] == "descriptor decoded"][0]
        self.assertFalse(decoded["pass"])


@unittest.skipIf(ant_sim is None, "pyusb is not installed")
class TestSparseAssetTag(unittest.TestCase):
    """The envelope with everything turned off: the cheapest exercise of the
    sparse path there is."""

    def _run(self, privacy_pages: bool, seconds: float = RUN_SECONDS):
        sensor = build("asset-tag")
        if privacy_pages:
            sensor.serial_number = None
        records = ant_sim.dry_run([sensor], seconds)
        return sensor, records, analyse(sensor, records)

    def test_a_tag_with_a_privacy_posture_emits_nothing_but_a_heartbeat(self):
        sensor, records, summary = self._run(privacy_pages=True)
        # 900 s, 30 s heartbeat, two frames per set, nothing else: page 82's
        # operating-time counter is monotone, so it would survive an identity
        # change and fingerprint a battery swap - the leak that matters for a
        # node whose whole payload IS an identity.
        self.assertEqual(set(summary["pages"]), {"0x00"})
        self.assertEqual(summary["pages"]["0x00"], 60)
        self.assertEqual(summary["violations"]["count"], 0)

        heard = summary["telemetry"]
        self.assertIsNotNone(heard)
        self.assertTrue(heard["sparse"])
        self.assertEqual(heard["heartbeat_s"], 30)
        self.assertEqual(heard["fields"], [])

    def test_page_82_appears_only_without_the_privacy_posture(self):
        _, _, summary = self._run(privacy_pages=False)
        self.assertEqual(set(summary["pages"]), {"0x00", "0x52"})
        self.assertEqual(summary["pages"]["0x52"], 30, "one per heartbeat")

    def test_a_sparse_node_is_not_judged_against_a_period_it_never_claimed(self):
        # Section 8's failure mode, and why the flag is in the descriptor: a
        # receiver measuring 60 transmissions against a 4 Hz period would
        # report 98% loss for a node working exactly as specified.
        _, _, summary = self._run(privacy_pages=True)
        names = {c["name"] for c in summary["checks"]}
        self.assertIn("sparse cadence", names)
        self.assertNotIn("loss", names)
        self.assertNotIn("jitter", names)
        self.assertNotIn("common pages", names)

        failed = [c for c in summary["checks"] if not c["pass"]]
        self.assertEqual(
            failed, [],
            "; ".join(f"{c['name']}: {c['detail']}" for c in failed))


@unittest.skipIf(ant_sim is None, "pyusb is not installed")
class TestVerifierCatchesFaults(unittest.TestCase):
    """The instrument has to fail things, or a pass means nothing."""

    def _summary_of(self, records, sensor) -> dict:
        return analyse(sensor, records)

    def test_dropped_packets_are_reported_as_loss(self):
        sensor = build("power")
        records = ant_sim.dry_run([sensor], 120.0)
        thinned = [r for index, r in enumerate(records) if index % 20]
        summary = self._summary_of(thinned, sensor)

        loss = next(c for c in summary["checks"] if c["name"] == "loss")
        self.assertFalse(loss["pass"], loss["detail"])
        self.assertGreater(summary["loss_pct"], 4.0)

    def test_a_corrupted_accumulator_is_reported(self):
        sensor = build("power")
        records = ant_sim.dry_run([sensor], 120.0)

        # Jump the accumulated-power field by 5000 on one packet; only the
        # accumulator-vs-instantaneous cross-check can notice.
        t, device_type, device_number, payload = records[100]
        bumped = bytearray(payload)
        acc = (ap._rd_le16(payload, 4) + 5000) % ap.U16_WRAP
        bumped[4:6] = acc.to_bytes(2, "little")
        records[100] = (t, device_type, device_number, bytes(bumped))

        summary = self._summary_of(records, sensor)
        continuity = next(c for c in summary["checks"]
                          if c["name"] == "accumulator continuity")
        self.assertFalse(continuity["pass"], continuity["detail"])
        self.assertGreater(summary["violations"]["count"], 0)

    def test_a_stalled_transmitter_is_reported(self):
        sensor = build("power")
        records = ant_sim.dry_run([sensor], 120.0)
        # Every packet repeats the first: radio alive, sensor not. Loss and
        # jitter are zero and power decodes correctly forever, so every check
        # except liveness passes - which is why liveness exists.
        first = records[0]
        frozen = [(t, dt, dn, first[3]) for t, dt, dn, _ in records]
        summary = self._summary_of(frozen, sensor)

        liveness = next(c for c in summary["checks"]
                        if c["name"] == "sensor liveness")
        self.assertFalse(liveness["pass"], liveness["detail"])
        self.assertEqual(summary["event_advances"], 0)
        power = next(c for c in summary["checks"] if c["name"] == "power accuracy")
        self.assertTrue(power["pass"],
                        "the point of this case is that accuracy alone cannot "
                        "see a stalled sensor")

    def test_the_missing_common_pages_are_reported(self):
        sensor = build("power")
        records = ant_sim.dry_run([sensor], 120.0)
        stripped = [r for r in records
                    if r[3][0] not in (ap.PAGE_COMMON_MANUFACTURER,
                                       ap.PAGE_COMMON_PRODUCT)]
        summary = self._summary_of(stripped, sensor)
        common = next(c for c in summary["checks"] if c["name"] == "common pages")
        self.assertFalse(common["pass"], common["detail"])


@unittest.skipIf(ant_sim is None, "pyusb is not installed")
class TestSharedTorqueBaselineIsGarbage(unittest.TestCase):
    """Pin down what aerosense's write-back item 1 actually costs.

    ant_power_rx.c keeps one accumulator set for pages 0x11 and 0x12 and
    routes both into it; this reproduces that mistake against a real
    simulated stream so the replay test in zephyr_aerosense has a number to
    expect.
    """

    def test_one_baseline_for_two_pages_produces_absurd_power(self):
        sensor = build("power-torque", noise=0.0)
        records = ant_sim.dry_run([sensor], 120.0)
        torque_pages = [ap.decode_power_torque(payload)
                        for _, _, _, payload in records
                        if payload[0] in (ap.PAGE_POWER_WHEEL_TORQUE,
                                          ap.PAGE_POWER_CRANK_TORQUE)]

        shared = []
        for before, now in zip(torque_pages, torque_pages[1:], strict=False):
            d_period = ap.delta_u16(now["acc_period"], before["acc_period"])
            d_torque = ap.delta_u16(now["acc_torque"], before["acc_torque"])
            if d_period:
                shared.append(ap.power_from_torque(d_torque, d_period))

        per_page = []
        for page in (ap.PAGE_POWER_WHEEL_TORQUE, ap.PAGE_POWER_CRANK_TORQUE):
            series = [p for p in torque_pages if p["page"] == page]
            for before, now in zip(series, series[1:], strict=False):
                d_period = ap.delta_u16(now["acc_period"], before["acc_period"])
                d_torque = ap.delta_u16(now["acc_torque"], before["acc_torque"])
                if d_period:
                    per_page.append(ap.power_from_torque(d_torque, d_period))

        self.assertTrue(per_page)
        self.assertTrue(shared)

        # Keeping the series apart recovers transmitted power almost exactly
        # (no noise in this run, so anything left is accumulator rounding).
        per_page_mae = sum(abs(w - WATTS) for w in per_page) / len(per_page)
        self.assertLess(per_page_mae, 2.0)

        # Merging them does not: mean absolute error runs to tens of kilowatts.
        shared_mae = sum(abs(w - WATTS) for w in shared) / len(shared)
        self.assertGreater(shared_mae, 1000.0)
        self.assertGreater(max(shared), 100000.0)

        # Only about one sample in six is individually absurd - most land
        # where a receiver's smoothing accepts them or look like dropouts -
        # which is why this defect survives eyeball review on real hardware;
        # the replay test asserts on the aggregate instead.
        absurd = [w for w in shared if w > 3000.0 or w < 20.0]
        self.assertLess(len(absurd) / len(shared), 0.30)


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class TestLossAccounting(unittest.TestCase):
    """Loss the radio never reported did not happen on the radio.

    Would have caught a past bug: a libusb read timeout of 250 ms against a
    249.7 ms channel period cancelled transfers on top of the packets they
    awaited, inventing losses indistinguishable from on-air ones in every
    printed figure - except that the radio raised no RX_FAIL for them.
    """

    @staticmethod
    def run_of(expected, received, events):
        return ant_verify.loss_accounting({
            "channels": [{"expected_packets": expected, "packets": received}],
            "events": events,
        })

    def test_silent_loss_fails(self):
        # Eight missing, three RX_FAIL: shape of a real 300 s run before the
        # timeout fix.
        result = self.run_of(1201, 1193, {"RX_FAIL": 3})
        self.assertEqual(result["missing"], 8)
        self.assertEqual(result["unaccounted"], 5)
        self.assertFalse(result["pass"])
        self.assertIn("without the radio noticing", result["verdict"])

    def test_loss_the_radio_owns_passes(self):
        # Same run after the fix: fewer missing, all announced.
        result = self.run_of(1200, 1195, {"RX_FAIL": 5})
        self.assertEqual(result["unaccounted"], 0)
        self.assertTrue(result["pass"])
        self.assertIn("on the air", result["verdict"])

    def test_a_packet_either_way_is_not_a_bug(self):
        # `missing` is a wall-clock estimate and an event can land after the
        # window closes, so off-by-one-or-two must not fail the check.
        self.assertTrue(self.run_of(1200, 1194, {"RX_FAIL": 4})["pass"])

    def test_no_events_at_all_is_the_loudest_case(self):
        result = self.run_of(1200, 1180, {})
        self.assertEqual(result["radio_fails"], 0)
        self.assertFalse(result["pass"])
        self.assertIn("USB path", result["verdict"])

    def test_replay_declines_to_judge(self):
        # A capture stores payloads, not channel events; reading their
        # absence as "the radio reported nothing" would blame the host for
        # every packet the air ate.
        self.assertIsNone(self.run_of(1200, 1180, None))

    def test_a_clean_run_has_nothing_to_account_for(self):
        self.assertIsNone(self.run_of(1200, 1200, {"RX_FAIL": 0}))

    def test_channel_collisions_are_the_receivers_own_loss(self):
        # The Garmin USB-m on four mixed-period channels, 2026-11-07: 166
        # missing, 11 RX_FAIL, 156 CHANNEL_COLLISION. Its stack reported
        # every one; calling 155 of them "after the radio" sent the reader
        # to a USB path that was fine.
        result = self.run_of(4966, 4800, {"EVENT_RX_FAIL": 11,
                                          "EVENT_CHANNEL_COLLISION": 156})
        self.assertEqual(result["collisions"], 156)
        self.assertEqual(result["unaccounted"], 0)
        self.assertTrue(result["pass"])
        self.assertIn("CHANNEL_COLLISION", result["verdict"])
        # Since 2026-11-21 a slot another radio stack took (RadiANT's MPSL
        # gate) is a collision too, and the verdict says so.
        self.assertIn("another radio stack", result["verdict"])
        self.assertNotIn("without the radio noticing", result["verdict"])

    def test_collisions_do_not_hide_silent_loss(self):
        result = self.run_of(1200, 1150, {"RX_FAIL": 5,
                                          "EVENT_CHANNEL_COLLISION": 5})
        self.assertEqual(result["unaccounted"], 40)
        self.assertFalse(result["pass"])
        self.assertIn("without the radio noticing", result["verdict"])


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class TestExtendedFields(unittest.TestCase):
    """The appended fields are positional, and the flag byte is the position.

    Every offset depends on which *earlier* fields turned up, so reading
    RSSI at a fixed byte works until a run without the channel id reports
    half a device number as a signal strength. Tests where a field is
    absent are the ones that matter.
    """

    # A real body off the bench: channel 0, page 0x10, flags 0xE0, then
    # #14871 / type 0x0B / trans 5, then dBm-type RSSI of -27 with a -80
    # threshold, then a receive timestamp of 0x4CEE ticks.
    REAL = bytes.fromhex("001059004eca376300e0173a0b0520e5b0ee4c")

    def test_all_three_fields(self):
        fields = ant_verify.extended_fields(self.REAL)
        self.assertEqual(fields["device_number"], 14871)
        self.assertEqual(fields["device_type"], 0x0B)
        self.assertEqual(fields["rssi_dbm"], -27)
        self.assertEqual(fields["rx_ticks"], 0x4CEE)

    def test_channel_id_only_is_what_the_tools_used_to_ask_for(self):
        body = self.REAL[:10] + self.REAL[10:14]
        fields = ant_verify.extended_fields(body[:9] + b"\x80" + body[10:])
        self.assertEqual(fields["device_number"], 14871)
        self.assertNotIn("rssi_dbm", fields)
        self.assertNotIn("rx_ticks", fields)

    def test_rssi_without_channel_id_moves_up_four_bytes(self):
        # Why the flag byte is read at all: at a fixed offset of 14 this
        # would return the -80 threshold, or nothing.
        body = self.REAL[:9] + b"\x40" + bytes([0x20, 0xE5, 0xB0])
        self.assertEqual(ant_verify.extended_fields(body)["rssi_dbm"], -27)

    def test_a_scale_we_cannot_read_is_not_reported(self):
        # Measurement types other than 0x20 are proprietary; a number on an
        # unknown scale printed as dBm is worse than no number.
        body = bytearray(self.REAL)
        body[14] = 0x00
        fields = ant_verify.extended_fields(bytes(body))
        self.assertNotIn("rssi_dbm", fields)
        self.assertEqual(fields["rx_ticks"], 0x4CEE)   # the rest still lines up

    def test_truncated_and_bare_bodies(self):
        self.assertEqual(ant_verify.extended_fields(self.REAL[:9]), {})
        self.assertEqual(ant_verify.extended_fields(self.REAL[:16]),
                         {"device_number": 14871, "device_type": 0x0B})
        self.assertEqual(ant_verify.extended_fields(b""), {})


@unittest.skipIf(ant_verify is None, "pyusb is not installed")
class TestRadioClock(unittest.TestCase):
    """Intervals measured on the dongle's clock instead of on Windows'."""

    PERIOD = 8182
    PAGE = bytes([0x10, 0x00, 0x00, 0x50, 0x00, 0x00, 0x64, 0x00])

    def analyzer(self):
        return ant_verify.ChannelAnalyzer("power", 0x0B, self.PERIOD,
                                          None, None, 2.105)

    def feed_run(self, ticks, host_step=8182 / 32768.0):
        a = self.analyzer()
        for i, tk in enumerate(ticks):
            page = bytes([0x10, i & 0xFF]) + self.PAGE[2:]
            a.feed(i * host_step, page,
                   {"rssi_dbm": -30 - (i % 3), "rx_ticks": tk & 0xFFFF})
        return a

    def test_a_wrap_is_subtracted_not_reconstructed(self):
        # The 16-bit counter at 32768 Hz rolls every 2 s (every eight packets
        # at this period); masked subtraction gets every one right without
        # needing to track the high bits.
        a = self.feed_run([1000 + i * self.PERIOD for i in range(40)])
        self.assertEqual(len(a.radio_intervals), 39)
        self.assertTrue(all(abs(d - self.PERIOD / 32768.0) < 1e-9
                            for d in a.radio_intervals))

    def test_a_gap_too_long_to_be_unambiguous_is_dropped(self):
        # Beyond 2 s the masked subtraction cannot tell one wrap from two;
        # the crude host clock is good enough to catch that and drop it.
        a = self.analyzer()
        a.feed(0.0, self.PAGE, {"rx_ticks": 0})
        a.feed(3.0, bytes([0x10, 1]) + self.PAGE[2:], {"rx_ticks": 500})
        self.assertEqual(a.radio_intervals, [])

    def test_signal_strength_is_summarised(self):
        summary = self.feed_run(
            [1000 + i * self.PERIOD for i in range(30)]).summary(
                ant_verify.DEFAULT_MAX_LOSS_PCT,
                ant_verify.DEFAULT_JITTER_FACTOR, None)
        self.assertEqual(summary["signal"]["n"], 30)
        self.assertEqual(summary["signal"]["max_dbm"], -30)
        self.assertEqual(summary["signal"]["min_dbm"], -32)
        self.assertAlmostEqual(summary["jitter"]["offgrid_radio_s"], 0.0)

    def test_a_lost_packet_moves_jitter_but_not_the_grid(self):
        # Skipping a slot doubles one interval; plain stddev reads that as
        # tens of ms of jitter even though every packet arrived on time,
        # which is why the raw figure would just track the loss figure.
        clean = self.feed_run([1000 + i * self.PERIOD for i in range(40)])
        holed = self.feed_run([1000 + i * self.PERIOD
                               for i in range(40) if i != 20])

        self.assertAlmostEqual(clean._offgrid(clean.radio_intervals), 0.0)
        self.assertAlmostEqual(holed._offgrid(holed.radio_intervals), 0.0)

        import statistics as st
        self.assertGreater(st.pstdev(holed.radio_intervals), 0.03)
        self.assertAlmostEqual(st.pstdev(clean.radio_intervals), 0.0)

    def test_a_dongle_that_reports_neither_still_works(self):
        # Replay, and any dongle that refuses the library config: everything
        # that predates these two fields must keep working without them.
        a = self.analyzer()
        for i in range(20):
            a.feed(i * 0.2497, bytes([0x10, i]) + self.PAGE[2:])
        summary = a.summary(ant_verify.DEFAULT_MAX_LOSS_PCT,
                            ant_verify.DEFAULT_JITTER_FACTOR, None)
        self.assertIsNone(summary["signal"])
        self.assertIsNone(summary["jitter"]["offgrid_radio_s"])
        self.assertIsNotNone(summary["jitter"]["offgrid_host_s"])
        self.assertTrue(any(c["name"] == "jitter" for c in summary["checks"]))


@unittest.skipIf(ant_sim is None, "pyusb is not installed")
class TestTxPowerOption(unittest.TestCase):
    """--tx-power sends one 0x60 after the assign, and nothing by default."""

    def _bring_up(self, tx_power):
        sent = []

        class Dev:
            def write(self, _ep, _data):
                pass

        real = ant_sim.command
        ant_sim.command = lambda _d, _r, msg_id, payload, _what: (
            sent.append((msg_id, bytes(payload))) or True)
        try:
            sensor = build("heart-rate")
            sensor.tx_power = tx_power
            sensor.bring_up(Dev(), None)
        finally:
            ant_sim.command = real
        return sent

    def test_no_power_message_by_default(self):
        ids = [m for m, _ in self._bring_up(None)]
        self.assertNotIn(ant_sim.MESG_CHANNEL_RADIO_TX_POWER_ID, ids)

    def test_power_message_follows_the_assign(self):
        sent = self._bring_up(3)
        ids = [m for m, _ in sent]
        self.assertEqual(ids.count(ant_sim.MESG_CHANNEL_RADIO_TX_POWER_ID), 1)
        at = ids.index(ant_sim.MESG_CHANNEL_RADIO_TX_POWER_ID)
        self.assertGreater(at, ids.index(ant_sim.MESG_ASSIGN_CHANNEL_ID))
        self.assertEqual(sent[at][1], bytes([0, 3]))



class TestPage84Encoder(unittest.TestCase):
    """encode_common_84() is decode_common_84()'s inverse."""

    def test_round_trip(self):
        cases = [
            ((ap.SUBPAGE_TEMPERATURE, 21.5), (ap.SUBPAGE_HUMIDITY, 45.0)),
            ((ap.SUBPAGE_TEMPERATURE, -5.0), (ap.SUBPAGE_PRESSURE, 101.33)),
            ((ap.SUBPAGE_WIND_SPEED, 12.34), (ap.SUBPAGE_WIND_DIRECTION, 270.0)),
            ((ap.SUBPAGE_CHARGE_CYCLES, 42), None),
        ]
        for slot0, slot1 in cases:
            with self.subTest(slot0=slot0, slot1=slot1):
                body = ap.encode_common_84(slot0, slot1)
                self.assertEqual(len(body), 8)
                self.assertEqual(body[0], 0x54)
                decoded = ap.decode_common_84(body)["slots"]
                for got, want in zip(decoded, (slot0, slot1)):
                    if want is None:
                        self.assertEqual(got["subpage"], ap.SUBPAGE_INVALID)
                        self.assertIsNone(got["value"])
                    else:
                        self.assertEqual(got["subpage"], want[0])
                        self.assertAlmostEqual(got["value"], want[1], places=6)

    def test_the_documents_worked_example(self):
        # ANT+ Common Pages Figure 6-8: [54][FF][01][03][6B][0A][EA][19],
        # 26.67 degC and 66.34 %RH - the vector radiant's C test also uses.
        self.assertEqual(
            ap.encode_common_84((ap.SUBPAGE_TEMPERATURE, 26.67),
                                (ap.SUBPAGE_HUMIDITY, 66.34)),
            bytes([0x54, 0xFF, 0x01, 0x03, 0x6B, 0x0A, 0xEA, 0x19]))

    def test_a_value_that_does_not_fit_raises(self):
        with self.assertRaises(ValueError):
            ap.encode_common_84((ap.SUBPAGE_HUMIDITY, -1.0), None)
        with self.assertRaises(ValueError):
            ap.encode_common_84((ap.SUBPAGE_TEMPERATURE, 400.0), None)
        with self.assertRaises(ValueError):
            ap.encode_common_84((ap.SUBPAGE_TEMP_MIN + 5, 1.0), None)


@unittest.skipIf(ant_sim is None, "pyusb is not installed")
class TestPage84Injection(unittest.TestCase):
    """--page84 puts exactly one page-84 frame on air per offset."""

    def _page84_slots(self, offsets, seconds=900.0):
        sensor = build("heart-rate")
        sensor.page84_at = sorted(offsets)
        records = ant_sim.dry_run([sensor], seconds)
        return sensor, [(t, payload) for t, _dt, _dn, payload in records
                        if payload[0] == 0x54]

    def test_one_frame_per_offset_in_the_nearest_slot(self):
        offsets = [60.0, 720.0]
        sensor, frames = self._page84_slots(offsets)
        self.assertEqual(len(frames), len(offsets))
        for (t, payload), want in zip(frames, offsets):
            # The nearest slot: within half a period of the offset.
            self.assertLessEqual(abs(t - want), sensor.period_s / 2 + 1e-9)
            slots = ap.decode_common_84(payload)["slots"]
            self.assertEqual(slots[0]["subpage"], ap.SUBPAGE_TEMPERATURE)
            self.assertAlmostEqual(slots[0]["value"],
                                   sensor.PAGE84_TEMPERATURE_C)
            self.assertEqual(slots[1]["subpage"], ap.SUBPAGE_HUMIDITY)
            self.assertAlmostEqual(slots[1]["value"],
                                   sensor.PAGE84_HUMIDITY_PCT)
        self.assertEqual(sensor.page84_at, [])

    def test_one_slot_only(self):
        # The slot before and after carry the strap's own pages: one frame,
        # not a run of them, which is what the receiver's gate must see.
        sensor = build("heart-rate")
        sensor.page84_at = [60.0]
        stream = ant_sim.dry_run([sensor], 120.0)
        hits = [i for i, r in enumerate(stream) if r[3][0] == 0x54]
        self.assertEqual(len(hits), 1)
        for neighbour in (stream[hits[0] - 1], stream[hits[0] + 1]):
            self.assertNotEqual(neighbour[3][0], 0x54)
            self.assertIn(neighbour[3][0] & 0x7F,
                          (ap.PAGE_HR_PREVIOUS_BEAT, ap.PAGE_HR_DEFAULT,
                           ap.PAGE_HR_CUMULATIVE_TIME, ap.PAGE_HR_MANUFACTURER,
                           ap.PAGE_HR_PRODUCT, ap.PAGE_HR_CAPABILITIES,
                           ap.PAGE_COMMON_MANUFACTURER,
                           ap.PAGE_COMMON_PRODUCT))

    def test_no_offsets_means_no_page_84(self):
        _sensor, frames = self._page84_slots([])
        self.assertEqual(frames, [])

    def test_the_cli_refuses_an_offset_that_never_comes_due(self):
        # 'nan' parsed by float() never satisfied the due check and held
        # back every offset behind it: --page84 nan,1 sent nothing.
        import argparse
        for bad in ("nan,1", "1,inf", "-inf", "-5", "1,x"):
            with self.assertRaises(argparse.ArgumentTypeError, msg=bad):
                ant_sim._page84_offsets(bad)
        self.assertEqual(ant_sim._page84_offsets("60,720.5"), [60.0, 720.5])

    def test_the_sensor_refuses_a_non_finite_offset(self):
        with self.assertRaises(ValueError):
            rng = random.Random(7)
            ant_sim.HeartRateSensor(
                0, 1, 5, ant_sim.Signal(WATTS, 0.0, rng),
                ant_sim.Signal(RPM, 0.0, rng),
                page84_at=[float("nan"), 1.0])


@unittest.skipIf(ant_sim is None, "pyusb is not installed")
class TestBscStandaloneSensors(unittest.TestCase):
    """Speed (0x7B) and cadence (0x7A) masters: the spec's page rotation.

    Checked on the sim's own output, not through ant_verify, which has no
    rule for these device types yet.
    """

    def test_registered_profiles(self):
        self.assertIs(ant_sim.SENSORS["bike-speed"], ant_sim.SpeedSensor)
        self.assertIs(ant_sim.SENSORS["bike-cadence"], ant_sim.CadenceSensor)

    def test_background_every_65th_message_and_toggle_every_4(self):
        for profile, device_type in (
                ("bike-speed", ap.BSC_SPEED_DEVICE_TYPE),
                ("bike-cadence", ap.BSC_CADENCE_DEVICE_TYPE)):
            sensor = build(profile)
            count = 200
            records = ant_sim.dry_run([sensor],
                                      count * sensor.period_s + 1e-6)
            self.assertEqual(len(records), count, profile)
            for message, (_, dt, _, payload) in enumerate(records, start=1):
                self.assertEqual(dt, device_type, profile)
                got = ap.decode(payload, dt)
                if message % 65 == 0:
                    page = (message // 65 - 1) % 3 + 1
                else:
                    page = 0
                where = f"{profile} message {message}"
                self.assertEqual(got["page"], page, where)
                self.assertEqual(got["toggle"], ((message - 1) // 4) & 1, where)
                if page == 1:
                    self.assertEqual(got["operating_s"] % 2, 0, where)
                elif page == 2:
                    self.assertEqual(got["manufacturer_id"], 0xFF, where)
                elif page == 3:
                    self.assertEqual(got["hw_version"], 1, where)
                    self.assertEqual(got["model_number"], 1, where)


class _StubSensor:
    def __init__(self, channel: int, period_s: float):
        self.channel = channel
        self.period_s = period_s
        self.label = "stub"

    def next_payload(self) -> bytes:
        return bytes(8)


class _StubDev:
    def __init__(self):
        self.writes = 0

    def write(self, _ep, _data):
        self.writes += 1


class _ScriptedReader:
    """Hands out (msg_id, body) frames at fixed offsets from the first call,
    returning None in between, as ant_probe's reader does on a quiet bus."""

    def __init__(self, timed_frames):
        self.timed = list(timed_frames)
        self.t0 = None

    def next_frame(self, deadline: float):
        import time
        now = time.monotonic()
        if self.t0 is None:
            self.t0 = now
        if self.timed and now - self.t0 >= self.timed[0][0]:
            return self.timed.pop(0)[1]
        target = deadline
        if self.timed:
            target = min(target, self.t0 + self.timed[0][0])
        time.sleep(max(0.0, min(target - now, 0.005)))
        return None


@unittest.skipIf(ant_sim is None, "pyusb is not installed")
class TestRunPacing(unittest.TestCase):
    """A skipped slot (EVENT_CHANNEL_COLLISION) is a pacing tick."""

    def _event(self, ch: int, code: int):
        return (ant_sim.MESG_RESPONSE_EVENT_ID,
                bytes([ch, ant_sim.MESG_EVENT_ID, code]))

    def test_collisions_hold_off_the_wall_clock_fallback(self):
        # Period 100 ms: the fallback fires 200 ms after the last tick.
        # EVENT_TX every 300 ms with collisions 100 and 200 ms after each:
        # only the collisions keep the deadline ahead.
        tx = self._event(0, ant_sim.EVENT_TX)
        col = self._event(0, ant_sim.EVENT_CHANNEL_COLLISION)
        timed = []
        for k in range(3):
            base = 0.05 + 0.3 * k
            timed += [(base, tx), (base + 0.1, col), (base + 0.2, col)]
        stats = ant_sim.run(_StubDev(), _ScriptedReader(timed),
                            [_StubSensor(0, 0.1)], 0.95, False)
        st = stats[0]
        self.assertEqual(st["events"], 3)
        self.assertEqual(st["collisions"], 6)
        self.assertEqual(st["fallback"], 0, st)
        self.assertEqual(st["sent"], 3, "a collision wrote a payload")

    def test_without_collisions_the_same_gap_falls_back(self):
        # The control: the same EVENT_TXs with no collisions leave 300 ms
        # gaps, past the 200 ms fallback.
        tx = self._event(0, ant_sim.EVENT_TX)
        timed = [(0.05 + 0.3 * k, tx) for k in range(3)]
        stats = ant_sim.run(_StubDev(), _ScriptedReader(timed),
                            [_StubSensor(0, 0.1)], 0.95, False)
        self.assertGreater(stats[0]["fallback"], 0)

    def test_the_summary_line_names_collisions_only_when_there_are_any(self):
        sensors = [_StubSensor(0, 0.25), _StubSensor(1, 0.125)]
        stats = {0: dict(sent=480, events=480, fallback=0, skipped=0,
                         collisions=0),
                 1: dict(sent=900, events=900, fallback=0, skipped=0,
                         collisions=60)}
        lines, fell_back = ant_sim.summary_lines(sensors, stats, 120.0)
        self.assertFalse(fell_back)
        self.assertEqual(lines[0], "  channel 0: 480 messages (480 expected), "
                                   "480 EVENT_TX")
        self.assertEqual(lines[1], "  channel 1: 900 messages (960 expected), "
                                   "900 EVENT_TX, 60 collisions")


@unittest.skipIf(ant_sim is None, "pyusb is not installed")
class TestStrideSensorConforms(unittest.TestCase):
    """StrideSensor runs ap.SdmMaster: the profile's own interleave, and
    page 70 answered as asked."""

    def test_rotation_is_the_profiles(self):
        sensor = build("sdm")
        pages = [sensor.next_payload() for _ in range(2 * ap.SDM_CYCLE)]
        ids = [p[0] for p in pages]
        self.assertEqual(ids[:8], [1, 1, 2, 2, 1, 1, 3, 3])
        self.assertEqual(ids[64:66], [0x50, 0x50])
        self.assertEqual(ids[130:132], [0x51, 0x51])
        # Page 3 is legitimate here: the sensor declares calories.
        self.assertTrue(sensor.CAPS & ap.SDM_CAP_CALORIES)

    def test_page_22_on_request(self):
        sensor = build("sdm")
        sensor.on_rx(ap.encode_common_70(ap.PAGE_SDM_CAPABILITIES, count=2))
        pages = [sensor.next_payload() for _ in range(8)]
        self.assertEqual(pages[2], ap.encode_sdm_capabilities(sensor.CAPS))
        self.assertEqual(pages[3], pages[2])
        self.assertFalse(sensor.reply_acked)

    def test_acknowledged_reply_through_run(self):
        # A request for one acknowledged copy: run() writes it as 0x4F and
        # paces the next page on EVENT_TRANSFER_TX_COMPLETED.
        sensor = build("sdm")
        sensor.on_rx(ap.encode_common_70(ap.PAGE_SDM_SUMMARY, count=0,
                                         acked=True))
        written = []

        class Dev:
            def write(self, _ep, data):
                written.append(bytes(data))

        ev = ant_sim.MESG_RESPONSE_EVENT_ID
        tx = (ev, bytes([0, ant_sim.MESG_EVENT_ID, ant_sim.EVENT_TX]))
        done = (ev, bytes([0, ant_sim.MESG_EVENT_ID,
                           ant_sim.EVENT_TRANSFER_TX_COMPLETED]))
        # Messages 0, 1 are page 1; the third send is the acknowledged
        # reply; its completion paces the fourth, which is page 2 again.
        timed = [(0.02, tx), (0.04, tx), (0.06, tx), (0.08, done)]
        stats = ant_sim.run(Dev(), _ScriptedReader(timed), [sensor], 0.2,
                            False)
        ids = [(w[2], w[4]) for w in written]
        self.assertEqual(ids, [(0x4E, 0x01), (0x4E, 0x01),
                               (0x4F, ap.PAGE_SDM_SUMMARY), (0x4E, 0x02)])
        self.assertEqual(stats[0]["events"], 4)
        self.assertEqual(stats[0]["fallback"], 0)
        self.assertEqual(sensor.master.req_left, 0)


if __name__ == "__main__":
    unittest.main()


@unittest.skipIf(ant_sim is None, "pyusb is not installed")
class TestShiftingSensor(unittest.TestCase):
    """The shifting sim drives ap.ShiftingLeader through each scenario and
    every frame it emits decodes as a defined 0x22 page."""

    DEFINED = {0x01, 0x02, 0x03, 0x04, 0x05, 0x4E, 0x4F, 0x52}

    def _frames(self, scenario: str, seconds: float = 70.0):
        s = ant_sim.ShiftingSensor(0, 0x3A17, 5,
                                   ant_sim.Signal(0, 0, random.Random(0)),
                                   ant_sim.Signal(0, 0, random.Random(0)),
                                   scenario=scenario)
        return [s.next_payload() for _ in range(int(seconds * 4))]

    def test_every_scenario_emits_only_defined_pages(self):
        for scenario in ant_sim.ShiftingSensor.SCENARIOS:
            frames = self._frames(scenario)
            self.assertTrue({f[0] for f in frames} <= self.DEFINED, scenario)
            for f in frames:
                self.assertNotIn("raw", ap.decode(f, ap.SHF_DEVICE_TYPE))

    def test_sweep_covers_the_cassette_and_both_ends(self):
        gears = set()
        last = None
        for f in self._frames("shift-sweep", 30.0):
            if f[0] == ap.PAGE_SHF_STATUS:
                gears.add(f[3] & 0x1F)
                last = ap.decode_shf_status(f)
        self.assertEqual(gears, set(range(12)))
        self.assertEqual(last["invalid_in_rear"], 1)
        self.assertEqual(last["invalid_out_rear"], 1)

    def test_events_and_trim_scenarios_move_their_pages(self):
        ev = [ap.decode_shf_events(f) for f in self._frames("events")
              if f[0] == ap.PAGE_SHF_EVENTS]
        self.assertGreater(ev[-1]["event_count"], 20)
        self.assertIn(0x03, {f[0] for f in self._frames("events")})
        trims = {ap.decode_shf_trim(f)["trim_rear"]
                 for f in self._frames("trim", 15.0) if f[0] == 4}
        self.assertEqual(trims, set(range(9)))



class TestBikeLightSensor(unittest.TestCase):
    """The bike light sim runs ap.LightMaster: every frame of every scenario
    decodes as a 0x23 page, and an Edge's Connect makes it a main light."""

    def _sensor(self, scenario: str):
        return ant_sim.BikeLightSensor(0, 0x3A17, 5,
                                       ant_sim.Signal(0, 0, random.Random(0)),
                                       ant_sim.Signal(0, 0, random.Random(0)),
                                       scenario=scenario)

    def test_every_scenario_emits_only_light_pages(self):
        for scenario in ant_sim.BikeLightSensor.SCENARIOS:
            s = self._sensor(scenario)
            frames = [s.next_payload() for _ in range(int(90 * 8))]
            self.assertTrue({f[0] for f in frames} <= {1, 2, 80, 81}, scenario)
            for f in frames:
                self.assertNotIn("raw", ap.decode(f, ap.LGT_DEVICE_TYPE))

    def test_modes_and_battery_scenarios_move(self):
        s = self._sensor("modes")
        modes = {ap.decode_lgt_state(f)["mode"]
                 for f in (s.next_payload() for _ in range(60 * 8)) if f[0] == 1}
        self.assertGreaterEqual(len(modes), 5)
        s = self._sensor("low-battery")
        levels = {ap.decode_lgt_state(f)["battery"]
                  for f in (s.next_payload() for _ in range(70 * 8)) if f[0] == 1}
        self.assertEqual(levels, {2, 3, 4, 5})

    def test_an_edge_connect_reaches_the_master(self):
        s = self._sensor("taillight")
        s.on_rx(bytes([0x21, 0x01, 0xFF, 0x04, 0x58, 0x8A, 0x64, 0x76]))
        self.assertEqual(s.master.role, ap.LGT_MAIN)
        self.assertEqual(ap.decode_lgt_state(s.next_payload())["light_index"], 1)


@unittest.skipIf(ant_sim is None, "pyusb is not installed")
class TestEquipmentComponentProfiles(unittest.TestCase):
    """The ec-* profiles: tools/ec_reference.py's devices on the air, every
    payload a page tools/ant_component.py decodes for that kind."""

    def test_every_reference_device_has_a_profile(self):
        import ec_reference
        self.assertEqual(
            sorted(n for n in ant_sim.SENSORS if n.startswith("ec-")),
            sorted("ec-" + n for n in ec_reference.REFERENCE))
        self.assertEqual(len(ec_reference.REFERENCE), 24)

    def test_dry_run_decodes_on_every_profile(self):
        import ant_component as A
        for name in sorted(n for n in ant_sim.SENSORS if n.startswith("ec-")):
            with self.subTest(name):
                s = build(name)
                kind = s.component.kind
                # page 48 goes at least every 128 messages (actuator 13.3):
                # 32 s on the standby grid, plus the queued pages before it
                records = ant_sim.dry_run(
                    [s], 40.0 if kind in A.STANDBY_GRID_KINDS else 20.0)
                self.assertTrue(records)
                self.assertEqual(s.device_type, s.component.device_type)
                self.assertEqual(s.period, A.CHANNEL_PERIODS[kind])
                pages = {p[0] for _t, _d, _n, p in records}
                self.assertIn(1, pages)
                self.assertIn(48, pages)
                for _t, dt, dn, payload in records:
                    self.assertEqual((dt, dn, len(payload)),
                                     (s.device_type, 0x3A17, 8))
                    A.decode_page(kind, payload)       # raises if malformed

    def test_scripts_move_the_devices(self):
        s = build("ec-shift-lever-two-button")
        gears = set()
        for _ in range(int(8 / s.period_s)):
            s.next_payload()
            gears.add(s.component.gear)
        self.assertGreater(len(gears), 1)              # the lever tapped
        s = build("ec-strength-rep-counter")
        heads = [p for p in (s.next_payload() for _ in range(80))
                 if p is not None and p[0] == 2]
        self.assertTrue(heads)                         # reps went out

    def test_a_page_70_request_reaches_the_component(self):
        import ant_component as A
        s = build("ec-aero-helmet-vent")
        for _ in range(4):
            s.next_payload()
        s.on_rx(A.encode_page(s.component.kind, {
            "command_type": A.REQ_DATA_PAGE, "serial": 0xFFFF,
            "descriptor_1": 19, "descriptor_2": 1, "times": 1,
            "acknowledged": 0, "page": 57}, page=A.PAGE_REQUEST))
        got = [p for p in (s.next_payload() for _ in range(8))
               if p is not None and p[0] == 57]
        self.assertTrue(got)
        self.assertEqual((got[0][1], got[0][2]), (19, 1))
