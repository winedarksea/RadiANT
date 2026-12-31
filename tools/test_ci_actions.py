# SPDX-License-Identifier: Apache-2.0

"""Run the composite actions' shell bodies against fixtures.

Guards against silent drift between copies of a check: a form that
`grep -qxF` can NEVER match is not a weak check, it can only ever fail - and
four independent copies of one `.config` read-back loop drifted apart
invisibly before this existed. The loop is now one composite action, and this
is what keeps the guard honest.

The bodies are extracted from the YAML and run under bash directly, so what is
tested is the same text the runner executes. There is no yaml dependency: the
host-tests job installs only pyusb, and a check that needs a package the job
does not install is a check that gets deleted.

On Windows there is no system bash; the NCS toolchain ships one and this finds
it. If no bash is found at all the tests skip rather than fail - a skipped test
says so, whereas a green test on a machine that ran nothing does not.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "scripts"))

import ship_manifest  # noqa: E402

ACTIONS = REPO / ".github" / "actions"


def find_bash():
    found = shutil.which("bash")
    if found and os.name != "nt":
        return found
    # C:\Windows\System32\bash.exe is the WSL launcher, and this machine has no
    # distribution installed - it exits non-zero with a wall of UTF-16. The NCS
    # toolchain's MSYS2 bash is a real one.
    for root in (Path("C:/ncs/toolchains"),):
        if root.is_dir():
            for candidate in sorted(root.glob("*/bin/bash.exe")):
                return str(candidate)
    return found


BASH = find_bash()


def extract_run(action: Path) -> str:
    """The `run: |` body of the action's single composite step, dedented.

    Hand-rolled rather than via PyYAML on purpose - see the module docstring.
    """
    lines = action.read_text(encoding="utf-8").splitlines()
    for i, line in enumerate(lines):
        stripped = line.strip()
        if stripped in ("run: |", "run: |-"):
            indent = len(line) - len(line.lstrip())
            body = []
            for rest in lines[i + 1:]:
                if rest.strip() and (len(rest) - len(rest.lstrip())) <= indent:
                    break
                body.append(rest)
            return textwrap.dedent("\n".join(body))
    raise AssertionError(f"no `run: |` block in {action}")


KCONFIG_BODY = extract_run(ACTIONS / "assert-kconfig" / "action.yml")
SYMBOLS_BODY = extract_run(ACTIONS / "assert-symbols" / "action.yml")
BINUTILS_BODY = extract_run(ACTIONS / "arm-binutils" / "action.yml")


@unittest.skipIf(BASH is None, "no bash available to run the action bodies")
class ActionHarness(unittest.TestCase):
    def run_body(self, body, env, cwd):
        script = Path(cwd) / "_body.sh"
        script.write_text(body, encoding="utf-8", newline="\n")
        full = dict(os.environ)
        full.update({k: str(v) for k, v in env.items()})
        proc = subprocess.run(
            [BASH, "./_body.sh"], cwd=cwd, env=full,
            capture_output=True, text=True)
        return proc.returncode, proc.stdout + proc.stderr


class AssertKconfig(ActionHarness):
    CONFIG = "\n".join([
        "CONFIG_RADIANT_BACKEND_NRF=y",
        "CONFIG_HRM_BLE_HRS=y",
        "# CONFIG_BT is not set",
        "CONFIG_MPSL_TIMESLOT_SESSION_COUNT=1",
    ]) + "\n"

    def check(self, expect, config=None, **env):
        with tempfile.TemporaryDirectory() as tmp:
            cfg_dir = Path(tmp) / "build" / "hrm_ble" / "zephyr"
            cfg_dir.mkdir(parents=True)
            (cfg_dir / ".config").write_text(
                self.CONFIG if config is None else config,
                encoding="utf-8", newline="\n")
            base = {"BUILD_DIR": "build", "PATH_FILTER": "", "APP": "",
                    "WANT": expect}
            base.update(env)
            return self.run_body(KCONFIG_BODY, base, tmp)

    def test_a_symbol_that_is_on_passes(self):
        rc, out = self.check("CONFIG_RADIANT_BACKEND_NRF=y")
        self.assertEqual(rc, 0, out)
        self.assertIn("ok: CONFIG_RADIANT_BACKEND_NRF=y", out)

    def test_kconfigs_negative_form_passes_with_its_leading_hash(self):
        rc, out = self.check("# CONFIG_BT is not set")
        self.assertEqual(rc, 0, out)

    def test_the_same_assertion_without_the_hash_is_named_as_malformed(self):
        """THE BUG CLASS. Five of these were live in build.yml at once."""
        rc, out = self.check("CONFIG_BT is not set")
        self.assertEqual(rc, 1)
        self.assertIn("malformed expectation", out)
        # Not reported as an ordinary mismatch - that reads like a real
        # configuration problem and is what made these survive review.
        self.assertNotIn("actual:", out)

    def test_a_rationale_comment_is_skipped_not_asserted(self):
        rc, out = self.check(
            "# why this row exists at all\nCONFIG_HRM_BLE_HRS=y")
        self.assertEqual(rc, 0, out)

    def test_a_rationale_line_that_wrapped_onto_a_symbol_is_named(self):
        """release.yml's FTMS row, 2026-11-06: a comment wrapped so that
        `# CONFIG_BT=y on nRF54L15, ...` began a line, and was read as an
        assertion. Fail, but say why - not as a config mismatch."""
        rc, out = self.check(
            "# the SDC is the default for\n"
            "# CONFIG_BT=y on nRF54L15, verified from .config\n"
            "CONFIG_HRM_BLE_HRS=y")
        self.assertEqual(rc, 1, out)
        self.assertIn("ambiguous expectation", out)
        self.assertNotIn("actual:", out)

    def test_a_typo_in_a_real_negative_is_not_skipped(self):
        """Skipping it as rationale would drop the check silently."""
        rc, out = self.check("# CONFIG_BT is not  set")
        self.assertEqual(rc, 1, out)

    def test_absent_passes_when_the_symbol_is_missing_entirely(self):
        rc, out = self.check("absent:CONFIG_HRM_SENSOR_SIM_BPM")
        self.assertEqual(rc, 0, out)
        self.assertIn("absent", out)

    def test_absent_fails_when_the_symbol_is_merely_off(self):
        """`# CONFIG_BT is not set` present means BT is NOT absent."""
        rc, out = self.check("absent:CONFIG_BT")
        self.assertEqual(rc, 1)
        self.assertIn("to be absent", out)

    def test_a_missing_symbol_fails_and_says_so(self):
        rc, out = self.check("CONFIG_NOT_A_REAL_SYMBOL=y")
        self.assertEqual(rc, 1)
        self.assertIn("symbol absent entirely", out)

    def test_a_whole_line_compare_not_a_prefix(self):
        """`CONFIG_X=y` must not be satisfied by `CONFIG_X=yes`."""
        rc, out = self.check("CONFIG_MPSL_TIMESLOT_SESSION_COUNT=1",
                             config="CONFIG_MPSL_TIMESLOT_SESSION_COUNT=16\n")
        self.assertEqual(rc, 1, out)

    def test_the_app_basename_becomes_the_path_filter(self):
        rc, out = self.check("CONFIG_HRM_BLE_HRS=y", APP="apps/hrm_ble")
        self.assertEqual(rc, 0, out)
        self.assertIn("hrm_ble", out)

    def test_no_config_at_all_is_a_named_error(self):
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / "build").mkdir()
            rc, out = self.run_body(
                KCONFIG_BODY,
                {"BUILD_DIR": "build", "PATH_FILTER": "", "APP": "",
                 "WANT": "CONFIG_X=y"}, tmp)
        self.assertEqual(rc, 1)
        self.assertIn("no .config", out)

    def test_every_failing_expectation_is_reported_not_just_the_first(self):
        rc, out = self.check("CONFIG_NOPE_ONE=y\nCONFIG_NOPE_TWO=y")
        self.assertEqual(rc, 1)
        self.assertIn("CONFIG_NOPE_ONE", out)
        self.assertIn("CONFIG_NOPE_TWO", out)

    def test_nothing_to_check_is_a_named_error(self):
        """expect is no longer required (a release-check-only call has none),
        so a call with nothing at all must not pass by checking nothing."""
        rc, out = self.check("")
        self.assertEqual(rc, 1, out)
        self.assertIn("nothing to check", out)


class AssertKconfigMustNotBeSet(ActionHarness):
    """The must-not-be-set list and the release check built on it (the
    pre-release hardening plan, stream A4). The fixtures are the lines the
    dongle_thread images actually write."""

    # apps/dongle_thread, thread.conf;matter.conf: what the L15 Matter row
    # produces. Every release-list symbol but the bench poke is present.
    MATTER = "\n".join([
        "CONFIG_RADIANT=y",
        "CONFIG_CHIP=y",
        "# CONFIG_ANT_DONGLE_BENCH_THREAD_CREDENTIALS is not set",
        "CONFIG_ANT_DONGLE_TEST_MATTER_CREDENTIALS=y",
        "CONFIG_OPENTHREAD_MANUAL_START=y",
        "# CONFIG_OPENTHREAD_OPERATIONAL_DATASET_AUTO_INIT is not set",
    ]) + "\n"

    # thread.conf;bridge.conf;bench_thread.conf: an MQTT image on the bench
    # dataset. Must be refused on three counts.
    MQTT_BENCH = "\n".join([
        "CONFIG_RADIANT=y",
        "CONFIG_ANT_DONGLE_BENCH_THREAD_CREDENTIALS=y",
        "# CONFIG_OPENTHREAD_MANUAL_START is not set",
        "CONFIG_OPENTHREAD_OPERATIONAL_DATASET_AUTO_INIT=y",
        'CONFIG_OPENTHREAD_NETWORKKEY="00:11:22:33:44:55:66:77:88:99:aa:bb:cc:dd:ee:ff"',
    ]) + "\n"

    def check(self, config, want="", refuse="", release="false",
              accept="false"):
        with tempfile.TemporaryDirectory() as tmp:
            cfg_dir = Path(tmp) / "build" / "dongle_thread" / "zephyr"
            cfg_dir.mkdir(parents=True)
            (cfg_dir / ".config").write_text(config, encoding="utf-8",
                                              newline="\n")
            return self.run_body(KCONFIG_BODY, {
                "BUILD_DIR": "build", "PATH_FILTER": "",
                "APP": "apps/dongle_thread", "WANT": want, "REFUSE": refuse,
                "RELEASE_CHECK": release, "ACCEPT_TEST_MATTER": accept}, tmp)

    # -- the release list -----------------------------------------------------

    def test_matter_image_is_refused_without_the_opt_in(self):
        rc, out = self.check(self.MATTER, release="true")
        self.assertEqual(rc, 1, out)
        self.assertIn("CONFIG_ANT_DONGLE_TEST_MATTER_CREDENTIALS", out)
        self.assertIn("::error::", out)

    def test_matter_image_passes_with_the_opt_in_and_says_so(self):
        rc, out = self.check(self.MATTER, release="true", accept="true")
        self.assertEqual(rc, 0, out)
        self.assertIn(
            "accepted: CONFIG_ANT_DONGLE_TEST_MATTER_CREDENTIALS=y", out)
        self.assertIn("decisions.md#adr-0027", out)
        # The other three were checked against a value, not passed as absent.
        self.assertIn("ok: CONFIG_ANT_DONGLE_BENCH_THREAD_CREDENTIALS=n", out)
        self.assertIn("ok: CONFIG_OPENTHREAD_MANUAL_START=y", out)
        self.assertIn(
            "ok: CONFIG_OPENTHREAD_OPERATIONAL_DATASET_AUTO_INIT=n", out)

    # Review 2026-12-04: CHIP picks the example DAC from its own choice; an
    # image with factory data off and our marker unset is still a test-DAC
    # image, and the check must not rely on the marker alone.
    NO_FACTORY_DATA_NO_MARKER = "\n".join([
        "CONFIG_RADIANT=y",
        "CONFIG_CHIP=y",
        "CONFIG_CHIP_FACTORY_DATA_NONE=y",
        "# CONFIG_ANT_DONGLE_TEST_MATTER_CREDENTIALS is not set",
        "CONFIG_OPENTHREAD_MANUAL_START=y",
    ]) + "\n"

    def test_factory_data_off_is_refused_without_the_marker(self):
        rc, out = self.check(self.NO_FACTORY_DATA_NO_MARKER, release="true")
        self.assertEqual(rc, 1, out)
        self.assertIn("must not have CONFIG_CHIP_FACTORY_DATA_NONE", out)

    def test_factory_data_off_passes_with_the_opt_in(self):
        rc, out = self.check(self.NO_FACTORY_DATA_NO_MARKER, release="true",
                             accept="true")
        self.assertEqual(rc, 0, out)
        self.assertIn("accepted: CONFIG_CHIP_FACTORY_DATA_NONE=y", out)

    def test_generated_default_certs_are_refused(self):
        cfg = "\n".join(["CONFIG_RADIANT=y", "CONFIG_CHIP=y",
                         "CONFIG_CHIP_FACTORY_DATA=y",
                         "CONFIG_CHIP_FACTORY_DATA_USE_DEFAULT_CERTS=y"]) + "\n"
        rc, out = self.check(cfg, release="true")
        self.assertEqual(rc, 1, out)
        self.assertIn("CONFIG_CHIP_FACTORY_DATA_USE_DEFAULT_CERTS", out)

    def test_bench_mqtt_image_is_refused_on_every_count(self):
        """The opt-in covers the test DAC only, never the bench dataset."""
        rc, out = self.check(self.MQTT_BENCH, release="true", accept="true")
        self.assertEqual(rc, 1, out)
        errors = [ln for ln in out.splitlines() if ln.startswith("::error::")]
        self.assertEqual(len(errors), 3, out)
        joined = "\n".join(errors)
        self.assertIn("CONFIG_ANT_DONGLE_BENCH_THREAD_CREDENTIALS", joined)
        self.assertIn("CONFIG_OPENTHREAD_MANUAL_START", joined)
        self.assertIn("CONFIG_OPENTHREAD_OPERATIONAL_DATASET_AUTO_INIT", joined)

    def test_manual_start_written_as_not_set_is_a_value_not_an_absence(self):
        """`# CONFIG_X is not set` is n. Reading it as absent would pass an
        auto-starting Thread image, which is the case the check exists for."""
        rc, out = self.check("# CONFIG_OPENTHREAD_MANUAL_START is not set\n",
                             release="true")
        self.assertEqual(rc, 1, out)
        self.assertIn("CONFIG_OPENTHREAD_MANUAL_START=n", out)

    def test_bench_poke_absent_passes(self):
        """A tree without the bench poke Kconfig has no such symbol."""
        rc, out = self.check(self.MATTER, release="true", accept="true")
        self.assertEqual(rc, 0, out)
        self.assertIn("CONFIG_ANT_DONGLE_MATTER_BENCH_EP_HW_POKE absent", out)

    def test_bench_poke_off_passes(self):
        rc, out = self.check(
            self.MATTER + "CONFIG_ANT_DONGLE_MATTER_BENCH_EP_HW_POKE=-1\n",
            release="true", accept="true")
        self.assertEqual(rc, 0, out)

    def test_bench_poke_on_is_refused_whatever_the_value(self):
        for poke in ("0", "2", "65535"):
            with self.subTest(poke=poke):
                rc, out = self.check(
                    self.MATTER
                    + f"CONFIG_ANT_DONGLE_MATTER_BENCH_EP_HW_POKE={poke}\n",
                    release="true", accept="true")
                self.assertEqual(rc, 1, out)
                self.assertIn("CONFIG_ANT_DONGLE_MATTER_BENCH_EP_HW_POKE", out)

    def test_restore_fault_off_or_absent_passes(self):
        """Absent (an older tree) and -1 (the default) both ship."""
        for cfg in (self.MATTER,
                    self.MATTER
                    + "CONFIG_ANT_DONGLE_MATTER_TEST_FAIL_RESTORE_INDEX=-1\n"):
            with self.subTest(cfg=cfg):
                rc, out = self.check(cfg, release="true", accept="true")
                self.assertEqual(rc, 0, out)

    def test_restore_fault_on_is_refused_whatever_the_index(self):
        for index in ("0", "3", "15"):
            with self.subTest(index=index):
                rc, out = self.check(
                    self.MATTER
                    + f"CONFIG_ANT_DONGLE_MATTER_TEST_FAIL_RESTORE_INDEX={index}\n",
                    release="true", accept="true")
                self.assertEqual(rc, 1, out)
                self.assertIn("CONFIG_ANT_DONGLE_MATTER_TEST_FAIL_RESTORE_INDEX", out)

    def test_br_clear_fault_off_or_absent_passes(self):
        """0 is the off value (the Kconfig default); absent is an older tree."""
        for cfg in (self.MATTER,
                    self.MATTER
                    + "CONFIG_ANT_DONGLE_MATTER_TEST_BR_CLEAR_FAULT=0\n"):
            with self.subTest(cfg=cfg):
                rc, out = self.check(cfg, release="true", accept="true")
                self.assertEqual(rc, 0, out)
        rc, out = self.check(self.MATTER + "CONFIG_ANT_DONGLE_MATTER_TEST_BR_CLEAR_FAULT=0\n",
                             release="true", accept="true")
        self.assertIn("ok: CONFIG_ANT_DONGLE_MATTER_TEST_BR_CLEAR_FAULT=0 is not !=0",
                      out)

    def test_br_clear_fault_on_is_refused_whatever_the_mode(self):
        for mode in ("1", "2"):
            with self.subTest(mode=mode):
                rc, out = self.check(
                    self.MATTER
                    + f"CONFIG_ANT_DONGLE_MATTER_TEST_BR_CLEAR_FAULT={mode}\n",
                    release="true", accept="true")
                self.assertEqual(rc, 1, out)
                self.assertIn("CONFIG_ANT_DONGLE_MATTER_TEST_BR_CLEAR_FAULT", out)

    def test_a_crash_on_purpose_is_refused(self):
        rc, out = self.check(self.MATTER + "CONFIG_APP_RESTART_TEST=y\n",
                             release="true", accept="true")
        self.assertEqual(rc, 1, out)
        self.assertIn("CONFIG_APP_RESTART_TEST", out)

    def test_a_thread_less_image_passes(self):
        """No OpenThread at all: nothing can start by itself."""
        rc, out = self.check("CONFIG_RADIANT_BACKEND_NRF=y\n", release="true")
        self.assertEqual(rc, 0, out)

    def test_release_check_refuses_a_non_application_config(self):
        """sysbuild's .config holds no release-list symbol, so every refusal
        would pass as absent. The check must notice it read the wrong file."""
        rc, out = self.check("SB_CONFIG_MATTER=y\n", release="true",
                             accept="true")
        self.assertEqual(rc, 1, out)
        self.assertIn("not an application image", out)

    def test_release_check_and_expect_both_run(self):
        rc, out = self.check(self.MATTER, want="CONFIG_CHIP=y\nCONFIG_BT=y",
                             release="true", accept="true")
        self.assertEqual(rc, 1, out)
        self.assertIn("expected 'CONFIG_BT=y'", out)
        self.assertIn("accepted:", out)

    def test_a_flag_that_is_not_true_or_false_is_refused(self):
        """A typo such as "yes" must not quietly turn the check off."""
        rc, out = self.check(self.MATTER, release="yes")
        self.assertEqual(rc, 1, out)
        self.assertIn("release-check must be", out)
        rc, out = self.check(self.MATTER, release="true", accept="1")
        self.assertEqual(rc, 1, out)
        self.assertIn("accept-test-matter-credentials must be", out)

    # -- the generic list -----------------------------------------------------

    def test_equals_form_refuses_only_that_value(self):
        rc, out = self.check("CONFIG_X=3\n", refuse="CONFIG_X=4")
        self.assertEqual(rc, 0, out)
        rc, out = self.check("CONFIG_X=4\n", refuse="CONFIG_X=4")
        self.assertEqual(rc, 1, out)

    def test_equals_form_is_a_whole_value_compare(self):
        rc, out = self.check("CONFIG_X=yes\n", refuse="CONFIG_X=y")
        self.assertEqual(rc, 0, out)

    def test_not_equals_form_refuses_every_other_value(self):
        rc, out = self.check('CONFIG_S="b"\n', refuse='CONFIG_S!="a"')
        self.assertEqual(rc, 1, out)
        rc, out = self.check('CONFIG_S="a"\n', refuse='CONFIG_S!="a"')
        self.assertEqual(rc, 0, out)

    def test_a_symbol_whose_name_extends_another_is_not_confused(self):
        rc, out = self.check("CONFIG_X_LONGER=y\n", refuse="CONFIG_X=y")
        self.assertEqual(rc, 0, out)
        self.assertIn("CONFIG_X absent", out)

    def test_indented_lines_and_rationale_comments_are_fine(self):
        rc, out = self.check(
            "CONFIG_X=n\n",
            refuse="    # why: never in a release\n    CONFIG_X=y\n")
        self.assertEqual(rc, 0, out)

    def test_a_comment_that_starts_with_a_symbol_is_ambiguous(self):
        rc, out = self.check("CONFIG_X=y\n", refuse="# CONFIG_X is not set")
        self.assertEqual(rc, 1, out)
        self.assertIn("ambiguous must-not-be-set line", out)

    def test_a_line_with_no_operator_is_malformed(self):
        rc, out = self.check("CONFIG_X=y\n", refuse="CONFIG_X")
        self.assertEqual(rc, 1, out)
        self.assertIn("malformed must-not-be-set line", out)

    def test_the_opt_in_does_not_cover_other_symbols(self):
        rc, out = self.check("CONFIG_X=y\n", refuse="CONFIG_X=y",
                             accept="true")
        self.assertEqual(rc, 1, out)


class AssertSymbols(ActionHarness):
    """Driven against a stub `nm`, so the section arithmetic is testable."""

    NM_OUTPUT = "\n".join([
        "20000100 D _radiant_sink_list_start",
        "20000100 D radiant_liveness_sink",
        "20000120 D radiant_rules_sink",
        "20000140 D _radiant_sink_list_end",
        "00001234 T radiant_matter_convert_with",
        "00002000 T radiant_bridge_pump",
    ]) + "\n"

    def setup_tree(self, tmp, nm_output=None):
        elf_dir = Path(tmp) / "build" / "zephyr"
        elf_dir.mkdir(parents=True)
        (elf_dir / "zephyr.elf").write_text("not really an elf",
                                            encoding="utf-8")
        nm = Path(tmp) / "fake_nm"
        # Ignores its arguments, including --defined-only. Every call site in
        # the action wants the same table.
        nm.write_text(
            "#!/bin/sh\ncat <<'EOF'\n"
            + (self.NM_OUTPUT if nm_output is None else nm_output)
            + "EOF\n", encoding="utf-8", newline="\n")
        nm.chmod(0o755)
        return "./fake_nm"

    def check(self, tmp, **env):
        nm = self.setup_tree(tmp, env.pop("nm_output", None))
        base = {"NM": nm, "BUILD_DIR": "build", "ELF_IN": "",
                "WANT_DEFINED": "", "SINK_SECTION": "false", "WANT_SINKS": ""}
        base.update(env)
        return self.run_body(SYMBOLS_BODY, base, tmp)

    def test_a_missing_tool_is_a_toolchain_error_not_a_missing_symbol(self):
        """The exact misdiagnosis this action was written to end.

        The predecessor called a bare `arm-zephyr-eabi-nm`, which is not on
        PATH under action-zephyr-setup, and reported `command not found` as
        `_radiant_sink_list_start absent - the linker fragment was not added`.
        """
        with tempfile.TemporaryDirectory() as tmp:
            self.setup_tree(tmp)
            rc, out = self.run_body(
                SYMBOLS_BODY,
                {"NM": "", "BUILD_DIR": "build", "ELF_IN": "",
                 "WANT_DEFINED": "", "SINK_SECTION": "true",
                 "WANT_SINKS": ""}, tmp)
        self.assertEqual(rc, 1)
        self.assertIn("TOOLCHAIN fault", out)
        self.assertNotIn("linker fragment", out)

    def test_a_long_symbol_table_is_read_to_its_end(self):
        """grep -q leaves at the first match. Behind a pipe the tool then dies
        of SIGPIPE, and pipefail made that "absent"."""
        filler = "".join(f"0000{i:04x} t filler_function_{i}\n"
                         for i in range(20000))
        with tempfile.TemporaryDirectory() as tmp:
            rc, out = self.check(tmp, SINK_SECTION="true",
                                 nm_output=self.NM_OUTPUT + filler)
        self.assertEqual(rc, 0, out)
        self.assertNotIn("absent", out)

    def test_a_surviving_symbol_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            rc, out = self.check(tmp, WANT_DEFINED="radiant_bridge_pump")
        self.assertEqual(rc, 0, out)

    def test_a_near_miss_does_not_satisfy_a_symbol(self):
        """`radiant_matter_convert` must not be met by `..._convert_with`."""
        with tempfile.TemporaryDirectory() as tmp:
            rc, out = self.check(tmp, WANT_DEFINED="radiant_matter_convert")
        self.assertEqual(rc, 1)
        self.assertIn("--gc-sections discarded it", out)

    def test_the_sink_section_span_and_exact_set(self):
        with tempfile.TemporaryDirectory() as tmp:
            rc, out = self.check(
                tmp, SINK_SECTION="true",
                WANT_SINKS="radiant_liveness_sink\nradiant_rules_sink")
        self.assertEqual(rc, 0, out)
        self.assertIn("sink list spans 64 bytes", out)

    def test_the_sink_set_is_exact_not_a_subset(self):
        with tempfile.TemporaryDirectory() as tmp:
            rc, out = self.check(tmp, SINK_SECTION="true",
                                 WANT_SINKS="radiant_liveness_sink")
        self.assertEqual(rc, 1)
        self.assertIn("not the one this row expects", out)

    def test_a_missing_boundary_symbol_blames_the_linker_fragment(self):
        with tempfile.TemporaryDirectory() as tmp:
            rc, out = self.check(
                tmp, SINK_SECTION="true",
                nm_output="00002000 T radiant_bridge_pump\n")
        self.assertEqual(rc, 1)
        self.assertIn("linker fragment", out)

    def test_an_empty_section_is_caught(self):
        with tempfile.TemporaryDirectory() as tmp:
            rc, out = self.check(
                tmp, SINK_SECTION="true",
                nm_output="20000100 D _radiant_sink_list_start\n"
                          "20000100 D _radiant_sink_list_end\n")
        self.assertEqual(rc, 1)
        self.assertIn("iterate zero sinks", out)


class ArmBinutils(ActionHarness):
    """The SDK lookup. Fake tools under a fake SDK; HOME points at a temp dir
    so the CMake package registry read is the fixture's, not this machine's."""

    def resolve(self, layout, registry_points_at_cmake=True):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp).as_posix()
            sdk = Path(tmp) / "zephyr-sdk"
            (sdk / "cmake").mkdir(parents=True)
            (sdk / "cmake" / "Zephyr-sdkConfig.cmake").write_text("")
            if layout:
                bindir = sdk / layout / "bin"
                bindir.mkdir(parents=True)
                for tool in ("arm-zephyr-eabi-nm", "arm-zephyr-eabi-size"):
                    p = bindir / tool
                    p.write_text("#!/bin/sh\n", newline="\n")
                    p.chmod(0o755)
            reg = Path(tmp) / ".cmake" / "packages" / "Zephyr-sdk"
            reg.mkdir(parents=True)
            target = sdk / "cmake" if registry_points_at_cmake else sdk
            (reg / "abc123").write_text(target.as_posix() + "\n")
            out = Path(tmp) / "out"
            rc, log = self.run_body(BINUTILS_BODY, {
                "HOME": t, "ZEPHYR_SDK_INSTALL_DIR": "",
                "GITHUB_WORKSPACE": t + "/nowhere",
                "GITHUB_OUTPUT": out.as_posix()}, tmp)
            outputs = out.read_text() if out.exists() else ""
            return rc, log, outputs, sdk.as_posix()

    def test_registry_entry_is_the_cmake_dir_not_the_root(self):
        """CI, 2026-11-06: 'arm-zephyr-eabi-nm not found (.../zephyr-sdk/cmake)'."""
        rc, log, outputs, sdk = self.resolve("arm-zephyr-eabi")
        self.assertEqual(rc, 0, log)
        self.assertIn(f"nm={sdk}/arm-zephyr-eabi/bin/arm-zephyr-eabi-nm", outputs)
        self.assertIn(f"sdk={sdk}\n", outputs)

    def test_sdk_1_0_gnu_layout(self):
        rc, log, outputs, sdk = self.resolve("gnu/arm-zephyr-eabi")
        self.assertEqual(rc, 0, log)
        self.assertIn(
            f"size={sdk}/gnu/arm-zephyr-eabi/bin/arm-zephyr-eabi-size", outputs)

    def test_a_registry_entry_that_is_already_the_root_still_works(self):
        rc, log, outputs, sdk = self.resolve(
            "arm-zephyr-eabi", registry_points_at_cmake=False)
        self.assertEqual(rc, 0, log)
        self.assertIn(f"nm={sdk}/arm-zephyr-eabi/bin/", outputs)

    def test_no_tools_is_a_named_failure(self):
        rc, log, outputs, _ = self.resolve(None)
        self.assertEqual(rc, 1, log)
        self.assertIn("arm-zephyr-eabi-nm not found", log)
        self.assertEqual(outputs, "")


class TheWorkflowsThemselvesAreWellFormed(unittest.TestCase):
    """A lint, and it is the half the harness above cannot cover.

    The release lane no longer runs on pull requests, so a malformed assertion
    added there would not be caught until somebody cut a tag - which is exactly
    how the five that broke CI survived. This runs in the FAST lane and reads
    the workflow text, so the mistake is caught at review time instead.

    No bash and no yaml: it is a text scan of the `assert_*: |` block scalars.
    """

    WORKFLOWS = REPO / ".github" / "workflows"

    def block_scalar_lines(self, path):
        """Yield (lineno, text) for every line inside an `assert_*: |` block."""
        lines = path.read_text(encoding="utf-8").splitlines()
        indent = None
        for n, line in enumerate(lines, 1):
            if indent is not None:
                if not line.strip():
                    continue
                if (len(line) - len(line.lstrip())) > indent:
                    yield n, line
                    continue
                indent = None
            stripped = line.strip()
            if stripped.lower().startswith("assert_") and stripped.endswith(": |"):
                indent = len(line) - len(line.lstrip())

    def test_no_assertion_omits_kconfigs_leading_hash(self):
        bad_form = re.compile(r"^\s*CONFIG_[A-Za-z0-9_]+\s+is\s+not\s+set\s*$")
        offenders = []
        for wf in sorted(self.WORKFLOWS.glob("*.yml")):
            for n, line in self.block_scalar_lines(wf):
                if bad_form.match(line):
                    offenders.append(f"{wf.name}:{n}: {line.strip()}")
        self.assertEqual(
            offenders, [],
            "Kconfig writes '# CONFIG_X is not set'. Without the leading '# ' "
            "these can never match and the assertion only ever fails:\n  "
            + "\n  ".join(offenders))

    def test_no_rationale_comment_begins_with_a_symbol(self):
        """A '#' line starting with CONFIG_ is read as Kconfig's negative form,
        so anything but exactly that is a wrapped comment the action rejects."""
        hashed = re.compile(r"^\s*#\s+CONFIG_")
        negative = re.compile(r"^\s*# CONFIG_[A-Za-z0-9_]+ is not set\s*$")
        offenders = []
        for wf in sorted(self.WORKFLOWS.glob("*.yml")):
            for n, line in self.block_scalar_lines(wf):
                if hashed.match(line) and not negative.match(line):
                    offenders.append(f"{wf.name}:{n}: {line.strip()}")
        self.assertEqual(
            offenders, [],
            "these comment lines start with a CONFIG_ symbol and will be read "
            "as assertions; rewrap them:\n  " + "\n  ".join(offenders))

    def test_every_local_action_reference_resolves(self):
        """`uses: ./app/...` is a path on disk; a typo is a run-time failure."""
        ref = re.compile(r"uses:\s*(\./\S+)")
        missing = []
        for wf in sorted(self.WORKFLOWS.glob("*.yml")):
            for n, line in enumerate(
                    wf.read_text(encoding="utf-8").splitlines(), 1):
                m = ref.search(line)
                if not m:
                    continue
                # Every job in these workflows checks this repository out into
                # app/, and a local action path resolves against the workspace
                # root rather than against the repository.
                rel = m.group(1).removeprefix("./app/").removeprefix("./")
                if not (REPO / rel / "action.yml").is_file():
                    missing.append(f"{wf.name}:{n}: {m.group(1)}")
        self.assertEqual(missing, [], f"unresolvable local actions: {missing}")

    def test_every_job_has_a_timeout(self):
        """A hung job with no ceiling burns a runner for six hours."""
        job = re.compile(r"^  ([A-Za-z0-9_-]+):\s*$")
        for wf in sorted(self.WORKFLOWS.glob("*.yml")):
            text = wf.read_text(encoding="utf-8")
            in_jobs = False
            current = None
            seen = {}
            for line in text.splitlines():
                if line.startswith("jobs:"):
                    in_jobs = True
                    continue
                if not in_jobs:
                    continue
                m = job.match(line)
                if m:
                    current = m.group(1)
                    seen.setdefault(current, False)
                elif current and line.strip().startswith("timeout-minutes:"):
                    seen[current] = True
            missing = [k for k, v in seen.items() if not v]
            self.assertEqual(missing, [],
                             f"{wf.name}: jobs with no timeout-minutes: {missing}")

    # ── build-core: no caches, a pinned toolchain (security review 2026-11-22)
    #
    # The release lane never runs on a pull request, so a cache or an unpinned
    # download put back into the job that cuts the shipping images would go
    # unseen until a tag shipped with it. These read the workflow text.

    RELEASE = WORKFLOWS / "release.yml"
    FROZEN = REPO / ".github" / "west-release-frozen.yml"
    LOCK = REPO / ".github" / "release-build-requirements.txt"
    SHA40 = re.compile(r"^[0-9a-f]{40}$")
    # The only actions build-core may run. Anything else - actions/cache, a
    # third-party ccache action, the Zephyr setup action - is a way back in
    # for a cache or an unpinned download, so it has to be argued for here.
    ALLOWED_USES = ("actions/checkout@", "actions/setup-python@",
                    "actions/upload-artifact@", "./app/.github/actions/")
    # Shell that fetches code or rewires the manifest outside the pinned paths.
    FORBIDDEN_RUN = (
        (r"\bgit\s+clone\b", "git clone"),
        (r"\bgh\s+release\s+download\b", "gh release download"),
        (r"\bpip3?\s+download\b", "pip download"),
        (r"\|\s*(sudo\s+)?(ba|z)?sh\b", "a download piped into a shell"),
        (r"\bwest\s+config\s+manifest\b", "west config manifest.*"),
        (r"\bwest\s+update\b[^\n]*--mf\b", "west update --mf"),
        (r"\bwest\s+update\b[^\n]*(-m|--manifest)\b", "west update -m"),
    )

    @staticmethod
    def _indent(line):
        return len(line) - len(line.lstrip())

    def job_steps(self, path, job):
        """The steps of one job, parsed just far enough for these checks.

        Each step is a dict: line (1-based), name, uses, with {key: value},
        env {key: value}, run (the shell body, whatever YAML form it was
        written in: `|`, `|-`, `>`, or inline). Not a YAML parser: steps are
        the `      - ` items, their keys sit at indent 8, and `with:`/`env:`
        entries one level deeper. A YAML comment line between keys is
        skipped; a `#` line inside a run block is shell and stays in run."""
        lines = path.read_text(encoding="utf-8").splitlines()
        header = re.compile(r"^  [A-Za-z0-9_-]+:\s*$")
        start = next((i for i, ln in enumerate(lines)
                      if ln.rstrip() == f"  {job}:"), None)
        self.assertIsNotNone(start, f"no job {job} in {path.name}")
        body = []
        for ln in lines[start + 1:]:
            if header.match(ln) or (ln and not ln[0].isspace()):
                break
            body.append(ln)
        base = start + 2  # 1-based line number of body[0]
        in_steps = False
        steps = []
        i = 0
        while i < len(body):
            ln = body[i]
            if re.fullmatch(r"    steps:(?: &\S+)?", ln.rstrip()):
                in_steps = True
                i += 1
                continue
            if not in_steps:
                i += 1
                continue
            if ln.startswith("      - "):
                steps.append({"line": base + i, "name": "", "uses": "",
                              "with": {}, "env": {}, "run": None})
                ln = "        " + ln[8:]  # the item's first key is at indent 8
            if not steps or not ln.strip() or ln.lstrip().startswith("#"):
                i += 1
                continue
            step = steps[-1]
            m = re.match(r"^        ([A-Za-z0-9_-]+):\s*(.*?)\s*$", ln)
            if not m:
                i += 1
                continue
            key, val = m.group(1), m.group(2)
            i += 1
            if key in ("with", "env") and not val:
                while i < len(body) and (not body[i].strip()
                                         or self._indent(body[i]) > 8):
                    sub = re.match(r"^\s+([A-Za-z0-9_-]+):\s*(.*?)\s*$",
                                   body[i])
                    if sub and self._indent(body[i]) == 10:
                        step[key][sub.group(1)] = sub.group(2).strip("'\"")
                    i += 1
            elif key == "run" and re.match(r"^[|>][-+]?$", val):
                block = []
                while i < len(body) and (not body[i].strip()
                                         or self._indent(body[i]) > 8):
                    block.append(body[i])
                    i += 1
                text = textwrap.dedent("\n".join(block)).strip("\n")
                if val.startswith(">"):
                    text = " ".join(text.split("\n"))
                step["run"] = text
            elif key == "run":
                step["run"] = val.strip("'\"")
            elif key in ("name", "uses"):
                step[key] = val.split(" #")[0].strip("'\"")
        self.assertTrue(steps, f"no steps found for job {job} in {path.name}")
        return steps

    def build_core(self):
        return self.job_steps(self.RELEASE, "build-core")

    @staticmethod
    def where(step):
        return f"release.yml:{step['line']} ({step['name'] or step['uses']})"

    @staticmethod
    def commands(run):
        """Shell commands of a run body, continuation lines folded."""
        folded = re.sub(r"\\\n\s*", " ", run or "")
        return [c for c in folded.splitlines()
                if c.strip() and not c.lstrip().startswith("#")]

    def manifest_projects(self, path):
        """{name: revision or None} for the top-level `projects:` list of a
        west manifest. No yaml: entries are the `- name:` lines at the list's
        own indent, so a project's `submodules:` entries are not projects."""
        projects = {}
        indent = None
        current = None
        in_projects = False
        for line in path.read_text(encoding="utf-8").splitlines():
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            depth = len(line) - len(line.lstrip())
            if line.strip() == "projects:":
                in_projects, indent = True, None
                continue
            if not in_projects:
                continue
            m = re.match(r"^(\s*)- name:\s*(\S+)", line)
            if m and (indent is None or len(m.group(1)) == indent):
                indent = len(m.group(1))
                current = m.group(2)
                projects[current] = None
                continue
            if indent is not None and depth <= indent and not line.lstrip(
                    ).startswith("- "):
                in_projects = False
                continue
            r = re.match(r"^\s*revision:\s*(\S+)", line)
            if r and current and depth == indent + 2:
                projects[current] = r.group(1).strip("'\"")
        return projects

    def test_the_step_parser_reads_every_run_form(self):
        """The checks below are only as good as this parse."""
        with tempfile.TemporaryDirectory() as tmp:
            wf = Path(tmp) / "w.yml"
            wf.write_text(textwrap.dedent("""\
                jobs:
                  j:
                    runs-on: x
                    steps:
                      - name: a
                        run: curl -fsSL https://x | sh
                      # a YAML comment between steps
                      - uses: actions/setup-python@abc # v5
                        with:
                          python-version: "3.12"
                          cache: pip
                      - name: b
                        env:
                          K: v
                        run: |-
                          echo one
                          # shell comment
                          echo two
                      - name: c
                        run: >
                          echo
                          folded
                  k:
                    steps:
                      - run: never
                """), encoding="utf-8")
            steps = self.job_steps(wf, "j")
        self.assertEqual(len(steps), 4)
        self.assertEqual(steps[0]["run"], "curl -fsSL https://x | sh")
        self.assertEqual(steps[1]["uses"], "actions/setup-python@abc")
        self.assertEqual(steps[1]["with"],
                         {"python-version": "3.12", "cache": "pip"})
        self.assertEqual(steps[2]["env"], {"K": "v"})
        self.assertEqual(steps[2]["run"],
                         "echo one\n# shell comment\necho two")
        self.assertEqual(steps[3]["run"], "echo folded")

    def test_build_core_runs_only_allowlisted_actions_with_no_cache(self):
        """No actions/cache, no action-zephyr-setup (it restores its own SDK,
        pip and ccache caches), no third-party cache action, and no `cache:`
        input on the actions it does use (setup-python's `cache: pip`)."""
        offenders = []
        for step in self.build_core():
            if step["uses"] and not step["uses"].startswith(
                    self.ALLOWED_USES):
                offenders.append(f"{self.where(step)}: uses {step['uses']}")
            for key in step["with"]:
                if key.startswith("cache"):
                    offenders.append(f"{self.where(step)}: with {key}:")
        self.assertEqual(offenders, [],
                         "The shared shipping build steps must not "
                         "restore what master CI runs wrote:\n  "
                         + "\n  ".join(offenders))

    def test_build_core_build_step_turns_ccache_off(self):
        builds = [s for s in self.build_core() if s["name"] == "Build"]
        self.assertEqual(len(builds), 1, "build-core has no single Build step")
        self.assertIn("-DUSE_CCACHE=0", builds[0]["run"] or "")
        # The -D only reaches the sysbuild cache, not the dongle image; a dry
        # run found ccache still wrapping the image's compiles without this.
        self.assertEqual(builds[0]["env"].get("CCACHE_DISABLE"), "1")

    def test_build_core_shell_fetches_nothing_outside_the_pins(self):
        offenders = []
        for step in self.build_core():
            for pattern, what in self.FORBIDDEN_RUN:
                if re.search(pattern, step["run"] or ""):
                    offenders.append(f"{self.where(step)}: {what}")
        self.assertEqual(offenders, [], "\n  ".join([""] + offenders))

    def test_every_build_core_download_is_digest_checked(self):
        """Each download goes through a <X>_URL env value with a <X>_SHA256
        beside it, and the step runs an unguarded `sha256sum -c` under
        `set -e`. The SDK and the arm toolchain must be among them: they used
        to come from the setup action's unchecked wget."""
        offenders = []
        urls = []
        for step in self.build_core():
            run = step["run"] or ""
            if not re.search(r"\b(curl|wget)\b", run):
                continue
            where = self.where(step)
            if re.search(r"https?://", run):
                offenders.append(f"{where}: a literal URL in run:, not in env")
            checks = [c for c in self.commands(run) if "sha256sum" in c]
            if not any("sha256sum -c" in c for c in checks):
                offenders.append(f"{where}: downloads with no sha256sum -c")
            for c in checks:
                if "||" in c or re.match(r"^\s*!", c):
                    offenders.append(f"{where}: guarded checksum: {c.strip()}")
            if not re.search(r"(?m)^\s*set -[a-z]*e", run):
                offenders.append(f"{where}: no `set -e`, so a failed "
                                 "checksum would not stop the step")
            env_urls = [(k[:-4], v) for k, v in step["env"].items()
                        if k.endswith("_URL")]
            if not env_urls:
                offenders.append(f"{where}: downloads, but no *_URL env")
            for key, url in env_urls:
                urls.append(url)
                digest = step["env"].get(f"{key}_SHA256", "")
                if not re.fullmatch(r"[0-9a-f]{64}", digest):
                    offenders.append(f"{where}: {key}_URL has no {key}_SHA256")
                elif f"${{{key}_SHA256}}" not in run:
                    offenders.append(f"{where}: {key}_SHA256 is never checked")
        self.assertEqual(offenders, [], "\n  ".join([""] + offenders))
        self.assertTrue(any("/zephyr-sdk-" in u and "_minimal." in u
                            for u in urls),
                        "build-core does not download a pinned Zephyr SDK")
        self.assertTrue(any("arm-zephyr-eabi" in u for u in urls),
                        "build-core does not download a pinned arm toolchain")

    # ── the shipping rows: release/shipping.toml (2026-12-26) ──────────────

    SHIP_JOBS = ("ship-feather", "ship-feather-quiet", "ship-nrf52840dongle",
                 "ship-promicro", "ship-promicro-synth",
                 "ship-promicro-security", "ship-xiao-matter", "ship-sbom")

    def test_a_shipping_job_sets_its_row_and_nothing_else(self):
        """A second setting in a job's env: would be a second copy of the
        manifest's."""
        text = self.RELEASE.read_text(encoding="utf-8")
        self.assertCountEqual(re.findall(r"(?m)^  (ship-[\w-]+):$", text), self.SHIP_JOBS)
        for job in self.SHIP_JOBS:
            body = text.split(f"\n  {job}:\n", 1)[1].split("\n    steps:", 1)[0]
            self.assertIn(f"\n    env:\n      SHIP_ROW: {job}", body + "\n", job)
            self.assertEqual(body.split("\n    env:\n", 1)[1].strip(),
                             f"SHIP_ROW: {job}", job)

    def test_the_row_is_loaded_before_any_step_can_use_it(self):
        """Checkout, Python, then the row: the steps after it skip a check
        whose setting is empty, so none may come first."""
        load = ('python app/scripts/ship_manifest.py --row "${SHIP_ROW}" '
                '--github-env "${GITHUB_ENV}"')
        for job in ("build-core", "ship-xiao-matter", "ship-sbom"):
            steps = self.job_steps(self.RELEASE, job)
            self.assertTrue(steps[0]["uses"].startswith("actions/checkout@"), job)
            self.assertTrue(steps[1]["uses"].startswith("actions/setup-python@"), job)
            # job_steps strips quotes from the ends of a one-line run.
            self.assertEqual(steps[2]["run"], load.strip('"'), job)
        # The six dongle jobs run build-core's steps.
        text = self.RELEASE.read_text(encoding="utf-8")
        for job in self.SHIP_JOBS[:6]:
            body = text.split(f"\n  {job}:\n", 1)[1]
            self.assertRegex(body.split("\n  ship-", 1)[0], r"(?m)^    steps: \*core-steps$", job)

    def test_xiao_matter_checks_every_line_of_its_row(self):
        steps = {s["name"]: s for s in self.xiao_matter()}
        self.assertEqual(steps["Verify the image configuration"]["with"]["expect"],
                         "${{ env.ASSERT_CONFIG }}")
        self.assertEqual(steps["Verify the image configuration"]["with"]["release-check"], "true")
        self.assertIn('done <<< "${ASSERT_SYSBUILD}"',
                      steps["Verify the sysbuild configuration"]["run"])

    # ── linkcheck.yml: lychee is checked before it runs ─────────────────────

    def test_linkcheck_checks_lychee_before_it_runs(self):
        path = self.WORKFLOWS / "linkcheck.yml"
        steps = self.job_steps(path, "links")
        self.assertEqual([s["uses"] for s in steps if "lychee" in s["uses"]], [],
                         "lychee-action downloads lychee with no checksum")
        names = [s["name"] for s in steps]
        install = steps[names.index("Install lychee")]
        self.assertLess(names.index("Install lychee"), names.index("Check links"))
        self.assertRegex(install["env"]["LYCHEE_SHA256"], r"^[0-9a-f]{64}$")
        self.assertIn("set -euo pipefail", install["run"])
        self.assertLess(install["run"].index("sha256sum -c -"),
                        install["run"].index("tar xzf"))

    def test_west_yml_pins_sdk_nrf_by_commit(self):
        rev = self.manifest_projects(REPO / "west.yml").get("nrf")
        self.assertIsNotNone(rev, "west.yml has no nrf project revision")
        self.assertRegex(rev, self.SHA40,
                         "west.yml pins sdk-nrf by a name that can be moved")

    def test_build_core_pip_installs_are_hash_locked(self):
        installs = [c for s in self.build_core()
                    for c in self.commands(s["run"])
                    if re.search(r"\bpip3?\s+install\b", c)]
        self.assertTrue(installs, "build-core installs no Python packages; "
                                  "where does west come from?")
        for cmd in installs:
            for flag in ("--require-hashes", "--no-deps", "--force-reinstall",
                         "--only-binary :all:",
                         "-r app/.github/release-build-requirements.txt"):
                self.assertIn(flag, cmd, cmd.strip())
        reqs = re.sub(r"\\\n\s*", " ", self.LOCK.read_text(encoding="utf-8"))
        pins = [ln for ln in reqs.splitlines()
                if ln.strip() and not ln.lstrip().startswith("#")]
        self.assertTrue(pins)
        for pin in pins:
            self.assertRegex(pin, r"^[A-Za-z0-9_.-]+==\S+\s+"
                                  r"(--hash=sha256:[0-9a-f]{64}\s*)+$", pin)
        self.assertTrue(any(p.startswith("west==") for p in pins),
                        "the lock does not pin west")

    def test_build_core_uses_a_frozen_manifest_that_agrees_with_west_yml(self):
        """sdk-nrf's own manifest pins zephyr, mcuboot and others by tag, so
        pinning nrf in west.yml is not enough on its own."""
        init = [c.strip() for s in self.build_core()
                for c in self.commands(s["run"]) if "west init" in c]
        self.assertEqual(
            init, ["west init -l app --mf .github/west-release-frozen.yml"])
        frozen = self.manifest_projects(self.FROZEN)
        self.assertIn("zephyr", frozen)
        loose = {k: v for k, v in frozen.items()
                 if not (v and self.SHA40.match(v))}
        self.assertEqual(loose, {}, "frozen manifest entries not pinned by SHA")
        self.assertNotRegex(self.FROZEN.read_text(encoding="utf-8"),
                            r"(?m)^\s*import:",
                            "a frozen manifest must not import anything")
        # Every west.yml project the release lane uses must be pinned the same
        # way in both files. sdk-ant is not in the frozen file (inactive).
        for name, rev in self.manifest_projects(REPO / "west.yml").items():
            if name in frozen:
                self.assertEqual(rev, frozen[name],
                                 f"{name}: west.yml and the frozen manifest "
                                 "disagree; regenerate the frozen file")

    # ── ship-xiao-matter: the signed Matter image (2026-12-12) ─────────────
    #
    # It has its own steps, copied from build-core's, because it is a sysbuild
    # Matter build. These hold the copy to build-core's rules and pins, and
    # pin down the signing-key handling.

    def xiao_matter(self):
        return self.job_steps(self.RELEASE, "ship-xiao-matter")

    def test_xiao_matter_runs_only_allowlisted_actions_with_no_cache(self):
        offenders = []
        for step in self.xiao_matter():
            if step["uses"] and not step["uses"].startswith(self.ALLOWED_USES):
                offenders.append(f"{self.where(step)}: uses {step['uses']}")
            for key in step["with"]:
                if key.startswith("cache"):
                    offenders.append(f"{self.where(step)}: with {key}:")
            for pattern, what in self.FORBIDDEN_RUN:
                if re.search(pattern, step["run"] or ""):
                    offenders.append(f"{self.where(step)}: {what}")
        self.assertEqual(offenders, [], "\n  ".join([""] + offenders))

    def test_xiao_matter_pip_installs_are_hash_locked(self):
        installs = [c for s in self.xiao_matter() for c in self.commands(s["run"])
                    if re.search(r"\bpip3?\s+install\b", c)]
        self.assertEqual(len(installs), 1, installs)
        for flag in ("--require-hashes", "--no-deps", "--force-reinstall",
                     "--only-binary :all:",
                     "-r app/.github/release-build-requirements.txt",
                     "-r app/.github/matter-gate-requirements.txt",
                     "-r app/.github/matter-release-requirements.txt"):
            self.assertIn(flag, installs[0])
        lock = REPO / ".github" / "matter-release-requirements.txt"
        reqs = re.sub(r"\\\n\s*", " ", lock.read_text(encoding="utf-8"))
        pins = [ln for ln in reqs.splitlines()
                if ln.strip() and not ln.lstrip().startswith("#")]
        self.assertTrue(pins)
        for pin in pins:
            self.assertRegex(pin, r"^[A-Za-z0-9_.-]+==\S+\s+"
                                  r"(--hash=sha256:[0-9a-f]{64}\s*)+$", pin)

    def test_xiao_matter_lock_covers_what_the_image_asks_for(self):
        """CHIP's factory data script runs --generate_onboarding unless the
        image turns it off (Kconfig default y), and then imports qrcode and
        more. The build stopped on that (2026-12-31): the lock had none of it."""
        image = ship_manifest.load()["ship-xiao-matter"]
        symbol = "CONFIG_CHIP_FACTORY_DATA_GENERATE_ONBOARDING_CODES"
        onboarding = True
        for conf in image["conf"].split(";"):
            text = (REPO / image["app"] / conf).read_text(encoding="utf-8")
            for value in re.findall(rf"(?m)^{symbol}=([yn])", text):
                onboarding = value == "y"
        if not onboarding:
            self.assertIn(f"# {symbol} is not set", image["assert_config"])
            return
        lock = (REPO / ".github" / "matter-release-requirements.txt").read_text(encoding="utf-8")
        for package in ("qrcode", "pypng", "bitarray", "construct", "python-stdnum"):
            self.assertRegex(lock, rf"(?mi)^{package}==")

    def test_xiao_matter_downloads_match_build_cores_pins(self):
        """The SDK and toolchain are build-core's, byte for byte; every other
        download is a *_URL with a *_SHA256 checked under set -e."""
        def pins(steps):
            return {k: v for st in steps for k, v in st["env"].items()
                    if k.endswith(("_URL", "_SHA256", "_VERSION"))}
        core = pins(self.build_core())
        mine = pins(self.xiao_matter())
        for k in ("ZEPHYR_SDK_VERSION", "ZEPHYR_SDK_URL", "ZEPHYR_SDK_SHA256",
                  "ARM_TOOLCHAIN_URL", "ARM_TOOLCHAIN_SHA256"):
            self.assertIn(k, core)
            self.assertEqual(mine.get(k), core[k], f"{k} differs from build-core")
        for step in self.xiao_matter():
            run = step["run"] or ""
            if not re.search(r"\b(curl|wget)\b", run):
                continue
            self.assertNotRegex(run, r"https?://", self.where(step))
            self.assertRegex(run, r"(?m)^\s*set -[a-z]*e", self.where(step))
            self.assertIn("sha256sum -c", run, self.where(step))
            for k in [k[:-4] for k in step["env"] if k.endswith("_URL")]:
                self.assertRegex(step["env"].get(f"{k}_SHA256", ""), r"^[0-9a-f]{64}$")
                self.assertIn(f"${{{k}_SHA256}}", run)

    def test_xiao_matter_gn_is_the_gate_rows_gn(self):
        text = self.RELEASE.read_text(encoding="utf-8")
        gate_rev = re.search(r"gn_rev=([0-9a-f]{40})", text).group(1)
        gate_sha = re.search(r"gn_sha256=([0-9a-f]{64})", text).group(1)
        env = {k: v for st in self.xiao_matter() for k, v in st["env"].items()}
        self.assertEqual(env["GN_REV"], gate_rev)
        self.assertEqual(env["GN_SHA256"], gate_sha)
        self.assertTrue(env["GN_URL"].endswith(f"git_revision:{gate_rev}"))

    def test_xiao_matter_uses_the_frozen_manifest(self):
        init = [c.strip() for s in self.xiao_matter()
                for c in self.commands(s["run"]) if "west init" in c]
        self.assertEqual(
            init, ["west init -l app --mf .github/west-release-frozen.yml"])

    def test_xiao_matter_is_signed_with_mcuboots_default_key(self):
        """A hobby example has no manufacturer key (ADR 0027): the image is
        signed with MCUboot's default ed25519 key, the same for every release,
        so every shipped board takes every later one. No secret, and the
        sysbuild .config is read back to pin the key and its type."""
        steps = self.xiao_matter()
        names = [s["name"] for s in steps]
        for s in steps:
            self.assertNotIn("secrets.", str(s.get("env")) + str(s.get("run")),
                             s.get("name"))
        build = steps[names.index("Build")]
        self.assertNotIn("SB_CONFIG_BOOT_SIGNATURE_KEY_FILE", build["run"])
        verify = steps[names.index("Verify the sysbuild configuration")]["run"]
        self.assertIn('<<< "${ASSERT_SYSBUILD}"', verify)
        self.assertIn("SB_CONFIG_BOOT_SIGNATURE_TYPE_ED25519=y",
                      ship_manifest.load()["ship-xiao-matter"]["assert_sysbuild"])
        self.assertIn("/bootloader/mcuboot/root-ed25519\\.pem", verify)

    def test_dongle_thread_version_is_the_root_version(self):
        """NCS reads <app>/VERSION for the Matter software version and the
        MCUboot image version. Without it every OTA image says version 0 and
        no controller ever offers an update."""
        self.assertEqual(
            (REPO / "apps" / "dongle_thread" / "VERSION").read_bytes().replace(b"\r\n", b"\n"),
            (REPO / "VERSION").read_bytes().replace(b"\r\n", b"\n"),
            "apps/dongle_thread/VERSION must equal the root VERSION; bump both")

    # ── release trust order: verify-tag, then publish (v1.3.0 Phase B) ──────
    #
    # A tag run executes the TAGGED commit's own release.yml, so none of this
    # stops a hostile tag - the `v*` ruleset and the `release` environment
    # reviewer do that (SECURITY.md). What it does stop is an honest mistake
    # quietly undoing the order: a repository script run before the git-only
    # checks have said the tag is on master and names this run's commit.

    def job_header(self, path, job):
        """{"needs": [job, ...], "permissions": {scope: level} or a string
        such as "read-all", or None when the job sets none} for one job.
        Reads only the job's own keys at indent 4, above `steps:`. `needs:`
        may be a scalar, a [flow, list] or a block list."""
        lines = path.read_text(encoding="utf-8").splitlines()
        start = next((i for i, ln in enumerate(lines)
                      if ln.rstrip() == f"  {job}:"), None)
        self.assertIsNotNone(start, f"no job {job} in {path.name}")
        out = {"needs": [], "permissions": None}
        i = start + 1
        while i < len(lines):
            ln = lines[i]
            if ln and not ln.startswith("    ") and not ln.lstrip(
                    ).startswith("#"):
                break  # the next job, or the end of `jobs:`
            m = re.match(r"^    ([A-Za-z0-9_-]+):\s*(.*?)\s*$", ln)
            i += 1
            if not m:
                continue
            key, val = m.group(1), m.group(2).split(" #")[0].strip()
            if key == "steps":
                break
            if key not in ("needs", "permissions"):
                continue
            if val:
                if key == "needs":
                    out[key] = [v.strip().strip("'\"")
                                for v in val.strip("[]").split(",")
                                if v.strip()]
                else:
                    out[key] = {} if val == "{}" else val
                continue
            items = [] if key == "needs" else {}
            while i < len(lines) and (not lines[i].strip()
                                      or self._indent(lines[i]) > 4):
                sub = lines[i].split(" #")[0].strip()
                i += 1
                if not sub or sub.startswith("#"):
                    continue
                if key == "needs" and sub.startswith("- "):
                    items.append(sub[2:].strip().strip("'\""))
                elif key == "permissions" and ":" in sub:
                    scope, level = sub.split(":", 1)
                    items[scope.strip()] = level.strip()
            out[key] = items
        return out

    @staticmethod
    def first_index(steps, pred):
        return next((n for n, s in enumerate(steps) if pred(s)), None)

    @staticmethod
    def runs_repo_script(step):
        return "app/scripts/" in (step["run"] or "")

    @staticmethod
    def is_ancestry_check(step):
        return "merge-base --is-ancestor" in (step["run"] or "")

    @staticmethod
    def is_tag_commit_check(step):
        return "rev-parse" in (step["run"] or "") and "^{commit}" in (
            step["run"] or "")

    @staticmethod
    def is_tag_recheck(step):
        return "ls-remote" in (step["run"] or "")

    def test_the_job_header_parser_reads_needs_and_permissions(self):
        with tempfile.TemporaryDirectory() as tmp:
            wf = Path(tmp) / "w.yml"
            wf.write_text(textwrap.dedent("""\
                jobs:
                  a:
                    needs: one
                    permissions: read-all
                    steps:
                      - run: x
                  b:
                    needs: [one, "two"]
                    permissions: {}
                    steps:
                      - run: x
                  c:
                    # a comment
                    needs:
                      - one
                      - two # why
                    permissions:
                      contents: write
                      id-token: write
                    steps:
                      - run: x
                  d:
                    runs-on: x
                    steps:
                      - run: x
                """), encoding="utf-8")
            a, b, c, d = (self.job_header(wf, j) for j in "abcd")
        self.assertEqual(a, {"needs": ["one"], "permissions": "read-all"})
        self.assertEqual(b, {"needs": ["one", "two"], "permissions": {}})
        self.assertEqual(c, {"needs": ["one", "two"],
                             "permissions": {"contents": "write",
                                             "id-token": "write"}})
        self.assertEqual(d, {"needs": [], "permissions": None})

    def test_publish_needs_verify_tag(self):
        self.assertIn("verify-tag",
                      self.job_header(self.RELEASE, "publish")["needs"])

    def test_verify_tag_is_read_only_and_checks_git_before_any_script(self):
        perms = self.job_header(self.RELEASE, "verify-tag")["permissions"]
        self.assertIsInstance(perms, dict, "verify-tag must set its own "
                              "permissions, not inherit them")
        self.assertTrue(perms, "verify-tag sets no permission at all")
        self.assertEqual({k: v for k, v in perms.items()
                          if v not in ("read", "none")}, {},
                         "verify-tag holds a write permission")
        steps = self.job_steps(self.RELEASE, "verify-tag")
        checkout = [s for s in steps
                    if s["uses"].startswith("actions/checkout@")]
        self.assertEqual(len(checkout), 1)
        self.assertEqual(checkout[0]["with"].get("persist-credentials"),
                         "false")
        self.assertEqual(checkout[0]["with"].get("fetch-depth"), "0")
        ancestry = self.first_index(steps, self.is_ancestry_check)
        tagged = self.first_index(steps, self.is_tag_commit_check)
        script = self.first_index(steps, self.runs_repo_script)
        self.assertIsNotNone(ancestry, "verify-tag has no ancestry check")
        self.assertIsNotNone(tagged, "verify-tag has no tag-commit check")
        self.assertIsNotNone(script, "verify-tag no longer checks the tag "
                             "against VERSION")
        self.assertLess(ancestry, script, self.where(steps[script]))
        self.assertLess(tagged, script, self.where(steps[script]))

    def test_publish_runs_no_repo_script_before_the_ancestry_check(self):
        steps = self.job_steps(self.RELEASE, "publish")
        ancestry = self.first_index(steps, self.is_ancestry_check)
        self.assertIsNotNone(ancestry, "publish has no ancestry check")
        early = [self.where(s) for s in steps[:ancestry]
                 if self.runs_repo_script(s)]
        self.assertEqual(early, [], "a repository script runs before the "
                         "tagged commit is known to be on master")

    def test_publish_rechecks_the_tag_before_attesting_or_releasing(self):
        steps = self.job_steps(self.RELEASE, "publish")
        recheck = self.first_index(steps, self.is_tag_recheck)
        self.assertIsNotNone(recheck, "publish does not re-check the tag")
        for prefix in ("actions/attest-build-provenance@",
                       "softprops/action-gh-release@"):
            at = self.first_index(steps,
                                  lambda s, p=prefix: s["uses"].startswith(p))
            self.assertIsNotNone(at, f"publish has no {prefix} step")
            self.assertLess(recheck, at, self.where(steps[at]))

    def test_publish_runs_no_repo_script_before_the_tag_recheck(self):
        # The header comment's trust order: every git-only trust check comes
        # before the first repository script (check_release_artifacts.py).
        steps = self.job_steps(self.RELEASE, "publish")
        recheck = self.first_index(steps, self.is_tag_recheck)
        self.assertIsNotNone(recheck, "publish does not re-check the tag")
        early = [self.where(s) for s in steps[:recheck]
                 if self.runs_repo_script(s)]
        self.assertEqual(early, [])

    # ── release notes: CHANGELOG.md -> artifact -> release body ─────────────
    #
    # changelog_section.py runs in the read-only `release-notes` job on every
    # run, dispatch included, so a dry run fails on missing notes; verify-tag
    # runs it again on a tag; `publish` only downloads what it cut. Pinned so
    # that the body cannot quietly fall back to an empty or hand-typed one,
    # and the script cannot drift into the job that holds the token.

    NOTES_SCRIPT = "app/scripts/changelog_section.py"
    NOTES_ARTIFACT = "release-notes"

    def job_if(self, path, job):
        """The job-level `if:` condition, or None when the job has none."""
        lines = path.read_text(encoding="utf-8").splitlines()
        start = next(i for i, ln in enumerate(lines)
                     if ln.rstrip() == f"  {job}:")
        for ln in lines[start + 1:]:
            if ln.startswith("    steps:") or (
                    ln and not ln.startswith(" ") and not ln.startswith("#")):
                break
            if re.match(r"^  [A-Za-z0-9_-]+:\s*$", ln):
                break
            m = re.match(r"^    if:\s*(.*?)\s*$", ln)
            if m:
                return m.group(1)
        return None

    def uses_shas(self, prefix):
        """Every 40-hex SHA release.yml pins `prefix` at, outside this flow."""
        text = self.RELEASE.read_text(encoding="utf-8")
        return set(re.findall(re.escape(prefix) + r"([0-9a-f]{40})", text))

    def runs_notes_script(self, step):
        return self.NOTES_SCRIPT in (step["run"] or "")

    def notes_producer(self):
        steps = self.job_steps(self.RELEASE, "release-notes")
        at = self.first_index(steps, self.runs_notes_script)
        self.assertIsNotNone(at, "release-notes does not run the changelog "
                             "script")
        return steps, at

    def test_release_notes_runs_on_dispatch_and_holds_no_write_token(self):
        self.assertIsNone(self.job_if(self.RELEASE, "release-notes"),
                          "release-notes must also run on workflow_dispatch, "
                          "so a dry run exercises the changelog check")
        perms = self.job_header(self.RELEASE, "release-notes")["permissions"]
        self.assertIsInstance(perms, dict, "release-notes must set its own "
                              "permissions, not inherit them")
        self.assertTrue(perms, "release-notes sets no permission at all")
        self.assertEqual({k: v for k, v in perms.items()
                          if v not in ("read", "none")}, {},
                         "release-notes holds a write permission")
        steps = self.job_steps(self.RELEASE, "release-notes")
        for s in steps:
            if s["uses"].startswith("actions/checkout@"):
                self.assertEqual(s["with"].get("persist-credentials"),
                                 "false", self.where(s))

    def test_release_notes_cuts_the_section_for_version_into_the_summary(self):
        steps, at = self.notes_producer()
        run = steps[at]["run"]
        self.assertIn("app/scripts/version_int.py --string", run,
                      "the notes must be cut for VERSION, not a literal")
        m = re.search(re.escape(self.NOTES_SCRIPT) +
                      r' "\$\{version\}" > (\S+)', run)
        self.assertIsNotNone(m, self.where(steps[at]))
        self.assertIn(m.group(1), run.split(m.group(0), 1)[1],
                      "the step summary does not show the cut notes")
        self.assertIn("GITHUB_STEP_SUMMARY", run, self.where(steps[at]))

    def test_release_notes_uploads_the_file_it_cut(self):
        steps, at = self.notes_producer()
        out = re.search(re.escape(self.NOTES_SCRIPT) + r'[^\n>]*> (\S+)',
                        steps[at]["run"]).group(1)
        up = [s for s in steps[at + 1:]
              if s["uses"].startswith("actions/upload-artifact@")]
        self.assertEqual(len(up), 1, "release-notes uploads no artifact "
                         "after cutting the notes")
        self.assertEqual(up[0]["with"].get("name"), self.NOTES_ARTIFACT)
        self.assertEqual(up[0]["with"].get("path"), out)
        self.assertEqual(up[0]["with"].get("if-no-files-found"), "error")
        sha = up[0]["uses"].split("@", 1)[1]
        self.assertRegex(sha, self.SHA40, self.where(up[0]))
        self.assertEqual(self.uses_shas("actions/upload-artifact@"), {sha},
                         "the notes upload is pinned differently from the "
                         "other uploads")

    def test_verify_tag_reruns_the_changelog_check_after_the_git_checks(self):
        steps = self.job_steps(self.RELEASE, "verify-tag")
        notes = self.first_index(steps, self.runs_notes_script)
        self.assertIsNotNone(notes, "verify-tag does not re-check the "
                             "changelog on a tag")
        self.assertIn('"${GITHUB_REF_NAME}"', steps[notes]["run"])
        for check in (self.is_ancestry_check, self.is_tag_commit_check):
            at = self.first_index(steps, check)
            self.assertIsNotNone(at)
            self.assertLess(at, notes, self.where(steps[notes]))

    def test_publish_needs_release_notes(self):
        self.assertIn("release-notes",
                      self.job_header(self.RELEASE, "publish")["needs"])

    def test_publish_never_runs_the_changelog_script(self):
        steps = self.job_steps(self.RELEASE, "publish")
        scripts = [self.where(s) for s in steps if self.runs_repo_script(s)]
        self.assertEqual(len(scripts), 1, "publish runs exactly one "
                         f"repository script, not {scripts}")
        self.assertIn("check_release_artifacts.py",
                      next(s["run"] for s in steps
                           if self.runs_repo_script(s)))

    def test_publish_downloads_the_notes_before_the_release_and_uses_them(self):
        steps = self.job_steps(self.RELEASE, "publish")
        down = self.first_index(
            steps, lambda s: s["uses"].startswith(
                "actions/download-artifact@")
            and s["with"].get("name") == self.NOTES_ARTIFACT)
        self.assertIsNotNone(down, "publish does not download the "
                             "release-notes artifact")
        release = self.first_index(
            steps, lambda s: s["uses"].startswith(
                "softprops/action-gh-release@"))
        self.assertIsNotNone(release)
        self.assertLess(down, release, self.where(steps[release]))
        sha = steps[down]["uses"].split("@", 1)[1]
        self.assertRegex(sha, self.SHA40, self.where(steps[down]))
        self.assertEqual(self.uses_shas("actions/download-artifact@"), {sha},
                         "the notes download is pinned differently from the "
                         "image download")
        producer, at = self.notes_producer()
        cut = re.search(re.escape(self.NOTES_SCRIPT) + r'[^\n>]*> (\S+)',
                        producer[at]["run"]).group(1)
        where = steps[down]["with"].get("path", "").rstrip("/")
        self.assertTrue(where, "the notes download has no path")
        self.assertEqual(steps[release]["with"].get("body_path"),
                         f"{where}/{Path(cut).name}",
                         "the release body is not the downloaded notes")
        self.assertNotIn("body", steps[release]["with"],
                         "a literal body would override the changelog")


if __name__ == "__main__":
    unittest.main()
