# SPDX-License-Identifier: Apache-2.0

"""Tests for scripts/check_release_artifacts.py, the publish job's check.

The 2026-11-21 security review's case is the one that matters: a release-*
artifact under a different name, with a matching sidecar, used to stand in
for a required board image and pass a count-based check. Here that case, an
extra file, a missing row and a bad sum each run against fake download
directories laid out the way download-artifact (merge-multiple off) writes
them, and the real release.yml is parsed so the expected set tracks the
shipping jobs rather than a list in this file.

Here rather than beside the script because host-tests runs
`python -m unittest discover -s tools -p "test_*.py"`.
"""

import hashlib
import io
import re
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "scripts"))

import check_release_artifacts as cra  # noqa: E402

WORKFLOW = REPO / ".github" / "workflows" / "release.yml"

MINI = """\
name: x
jobs:
  ship-a:
    env:
      ARTIFACT: a.uf2
      ASSERT_CONFIG: |
        CONFIG_X=y
  build-core:
    env:
      ARTIFACT: b.uf2
  ship-c:
    env:
      BOARD: foo
      ARTIFACT: "c.zip"
  publish:
    steps:
      - run: true
"""


def sum_line(name, data):
    return f"{hashlib.sha256(data).hexdigest()}  {name}\n"


def make_artifact(root, name, data=None, files=None):
    """One download-artifact directory: release-<name>/{name, name.sha256}."""
    data = b"image " + name.encode() if data is None else data
    d = Path(root) / (cra.PREFIX + name)
    d.mkdir(parents=True)
    if files is None:
        files = {name: data, name + ".sha256": sum_line(name, data).encode()}
    for fn, content in files.items():
        (d / fn).write_bytes(content)
    return d


class ParseTest(unittest.TestCase):
    def test_real_workflow_has_the_nine_shipping_files(self):
        names = cra.release_artifacts(WORKFLOW.read_text(encoding="utf-8"))
        self.assertEqual(names, [
            "radiant_dongle.uf2",
            "radiant_dongle_feather_quiet.uf2",
            "radiant_dongle_nrf52840dongle.zip",
            "radiant_dongle_promicro.uf2",
            "radiant_dongle_promicro_synth.uf2",
            "radiant_dongle_promicro_security.uf2",
            "radiant_matter_xiao_nrf54lm20a.hex",
            "radiant_matter_xiao_nrf54lm20a.ota",
            "radiant_sbom.spdx.json",
        ])

    def test_publisher_downloads_only_the_shipping_job_outputs(self):
        workflow = WORKFLOW.read_text(encoding="utf-8")
        shipping_jobs = set(cra.shipping_jobs(workflow))
        publish = workflow.split("\n  publish:\n", 1)[1].split("\n  honest-corpus:\n", 1)[0]
        dependencies = set(re.findall(r"^      - (ship-[\w-]+)$", publish, re.M))
        sources = re.findall(r"\$\{\{ needs\.([\w-]+)\.outputs\.(artifact-id[\w-]*) \}\}", publish)
        self.assertEqual(dependencies, shipping_jobs)
        # One output per image: artifact-id for ARTIFACT, artifact-id-<x>
        # for ARTIFACT_<X>.
        want = []
        for job, names in cra.shipping_jobs(workflow).items():
            body = workflow.split(f"\n  {job}:\n", 1)[1]
            keys = re.findall(r"^      (ARTIFACT(?:_[A-Z0-9]+)?):", body.split("\n    steps", 1)[0], re.M)
            self.assertEqual(len(keys), len(names), job)
            want += [(job, "artifact-id" + k[len("ARTIFACT"):].lower().replace("_", "-")) for k in keys]
            for k in keys[1:]:
                out = "artifact-id" + k[len("ARTIFACT"):].lower().replace("_", "-")
                self.assertRegex(body, rf"(?m)^      {re.escape(out)}: \$\{{\{{ steps\.[\w-]+\.outputs\.artifact-id \}}\}}$", job)
        self.assertCountEqual(sources, want)
        download = publish.split("uses: actions/download-artifact@", 1)[1]
        download = download.split("\n      - ", 1)[0]
        self.assertIn("artifact-ids: ${{ steps.shipping.outputs.artifact-ids }}", download)
        self.assertNotRegex(download, r"(?m)^          (name|pattern):")

    def test_mini(self):
        self.assertEqual(cra.release_artifacts(MINI), ["a.uf2", "c.zip"])

    def test_shipping_job_without_artifact(self):
        bad = MINI.replace('      ARTIFACT: "c.zip"\n', "")
        with self.assertRaisesRegex(cra.CheckError, "expected exactly one ARTIFACT"):
            cra.release_artifacts(bad)

    def test_duplicate_name(self):
        bad = MINI.replace('"c.zip"', "a.uf2")
        with self.assertRaisesRegex(cra.CheckError, "appears twice"):
            cra.release_artifacts(bad)

    def test_path_in_name(self):
        bad = MINI.replace('"c.zip"', "../c.zip")
        with self.assertRaisesRegex(cra.CheckError, "plain file name"):
            cra.release_artifacts(bad)

    def test_shipping_job_with_two_artifact_settings(self):
        bad = MINI.replace('      ARTIFACT: "c.zip"\n',
                           '      ARTIFACT: "c.zip"\n      ARTIFACT: d.uf2\n')
        with self.assertRaisesRegex(cra.CheckError, "expected exactly one ARTIFACT"):
            cra.release_artifacts(bad)

    def test_a_job_may_ship_more_than_one_image(self):
        two = MINI.replace('      ARTIFACT: "c.zip"\n',
                           '      ARTIFACT: "c.zip"\n      ARTIFACT_OTA: c.ota\n')
        self.assertEqual(cra.release_artifacts(two), ["a.uf2", "c.zip", "c.ota"])
        self.assertEqual(cra.shipping_jobs(two)["ship-c"], ["c.zip", "c.ota"])

    def test_an_extra_image_still_needs_the_main_one(self):
        bad = MINI.replace('      ARTIFACT: "c.zip"\n', '      ARTIFACT_OTA: c.ota\n')
        with self.assertRaisesRegex(cra.CheckError, "expected exactly one ARTIFACT"):
            cra.release_artifacts(bad)

    def test_an_extra_image_setting_twice(self):
        bad = MINI.replace('      ARTIFACT: "c.zip"\n',
                           '      ARTIFACT: "c.zip"\n      ARTIFACT_OTA: c.ota\n      ARTIFACT_OTA: d.ota\n')
        with self.assertRaisesRegex(cra.CheckError, "appears twice"):
            cra.release_artifacts(bad)

    def test_an_extra_image_with_a_duplicate_name(self):
        bad = MINI.replace('      ARTIFACT: "c.zip"\n',
                           '      ARTIFACT: "c.zip"\n      ARTIFACT_OTA: a.uf2\n')
        with self.assertRaisesRegex(cra.CheckError, "appears twice"):
            cra.release_artifacts(bad)

    def test_no_shipping_jobs(self):
        with self.assertRaisesRegex(cra.CheckError, "no shipping jobs"):
            cra.release_artifacts(MINI.replace("ship-", "build-"))


class VerifyTest(unittest.TestCase):
    NAMES = ["a.uf2", "c.zip"]

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.tmp = Path(self._tmp.name)
        self.dl = self.tmp / "dist"
        self.dl.mkdir()
        self.out = self.tmp / "publish"

    def tearDown(self):
        self._tmp.cleanup()

    def run_check(self, names=None):
        with redirect_stdout(io.StringIO()):
            return cra.stage(cra.verify(names or self.NAMES, self.dl), self.out)

    def good(self):
        for n in self.NAMES:
            make_artifact(self.dl, n)

    def test_good(self):
        self.good()
        staged = self.run_check()
        self.assertEqual(sorted(p.name for p in self.out.iterdir()),
                         ["a.uf2", "a.uf2.sha256", "c.zip", "c.zip.sha256"])
        self.assertEqual([p.name for p in staged],
                         ["a.uf2", "a.uf2.sha256", "c.zip", "c.zip.sha256"])

    def test_binary_mode_sidecar_accepted(self):
        make_artifact(self.dl, "a.uf2")
        data = b"zip"
        make_artifact(self.dl, "c.zip", files={
            "c.zip": data,
            "c.zip.sha256": f"{hashlib.sha256(data).hexdigest()} *c.zip\n".encode()})
        self.run_check()

    def test_renamed_artifact_substitution(self):
        # The review's case: a required image replaced by a differently
        # named one with a perfectly good sidecar. Count is right, sums pass.
        make_artifact(self.dl, "a.uf2")
        make_artifact(self.dl, "evil.zip")
        with self.assertRaisesRegex(cra.CheckError,
                                    "unexpected entry.*release-evil.zip.*missing artifact: release-c.zip"):
            self.run_check()
        self.assertFalse(self.out.exists())

    def test_renamed_image_inside_the_right_artifact(self):
        make_artifact(self.dl, "a.uf2")
        data = b"evil"
        make_artifact(self.dl, "c.zip", files={
            "evil.zip": data, "evil.zip.sha256": sum_line("evil.zip", data).encode()})
        with self.assertRaisesRegex(cra.CheckError, "release-c.zip must hold exactly"):
            self.run_check()

    def test_extra_file_in_an_artifact(self):
        self.good()
        (self.dl / "release-a.uf2" / "README.txt").write_bytes(b"hi")
        with self.assertRaisesRegex(cra.CheckError, r"extra \['README.txt'\]"):
            self.run_check()

    def test_extra_artifact(self):
        self.good()
        make_artifact(self.dl, "sixth.uf2")
        with self.assertRaisesRegex(cra.CheckError, "unexpected entry.*release-sixth.uf2"):
            self.run_check()

    def test_stray_file_at_the_top(self):
        self.good()
        (self.dl / "loose.uf2").write_bytes(b"x")
        with self.assertRaisesRegex(cra.CheckError, "unexpected entry.*loose.uf2"):
            self.run_check()

    def test_missing_row(self):
        make_artifact(self.dl, "a.uf2")
        with self.assertRaisesRegex(cra.CheckError, "missing artifact: release-c.zip"):
            self.run_check()

    def test_missing_sidecar(self):
        make_artifact(self.dl, "a.uf2")
        make_artifact(self.dl, "c.zip", files={"c.zip": b"x"})
        with self.assertRaisesRegex(cra.CheckError, r"missing \['c.zip.sha256'\]"):
            self.run_check()

    def test_bad_sum(self):
        make_artifact(self.dl, "a.uf2")
        make_artifact(self.dl, "c.zip", files={
            "c.zip": b"tampered", "c.zip.sha256": sum_line("c.zip", b"orig").encode()})
        with self.assertRaisesRegex(cra.CheckError, "does not match its sidecar"):
            self.run_check()

    def test_sidecar_naming_another_file(self):
        make_artifact(self.dl, "a.uf2")
        make_artifact(self.dl, "c.zip", files={
            "c.zip": b"x", "c.zip.sha256": sum_line("a.uf2", b"x").encode()})
        with self.assertRaisesRegex(cra.CheckError, "names 'a.uf2'"):
            self.run_check()

    def test_sidecar_with_two_lines(self):
        make_artifact(self.dl, "a.uf2")
        make_artifact(self.dl, "c.zip", files={
            "c.zip": b"x",
            "c.zip.sha256": (sum_line("c.zip", b"x") + sum_line("d.zip", b"y")).encode()})
        with self.assertRaisesRegex(cra.CheckError, "want one line, got 2"):
            self.run_check()

    def test_subdirectory_in_an_artifact(self):
        self.good()
        (self.dl / "release-a.uf2" / "nested").mkdir()
        with self.assertRaisesRegex(cra.CheckError, "nested"):
            self.run_check()

    def test_out_dir_must_be_empty(self):
        self.good()
        self.out.mkdir()
        (self.out / "old.uf2").write_bytes(b"x")
        with self.assertRaisesRegex(cra.CheckError, "not empty"):
            self.run_check()


class MainTest(unittest.TestCase):
    def test_end_to_end_against_the_real_workflow(self):
        names = cra.release_artifacts(WORKFLOW.read_text(encoding="utf-8"))
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            for n in names:
                make_artifact(t / "dist", n)
            gho = t / "gh_output"
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = cra.main(["--workflow", str(WORKFLOW), "--downloads", str(t / "dist"),
                               "--out", str(t / "publish"), "--github-output", str(gho)])
            self.assertEqual(rc, 0, buf.getvalue())
            lines = gho.read_text(encoding="utf-8").splitlines()
            self.assertTrue(lines[0].startswith("files<<EOF_"))
            self.assertEqual(lines[-1], lines[0][len("files<<"):])
            listed = [Path(p).name for p in lines[1:-1]]
            self.assertEqual(listed, [x for n in names for x in (n, n + ".sha256")])

            # And the same tree with one image renamed fails, writing nothing.
            (t / "dist" / ("release-" + names[0])).rename(t / "dist" / "release-other.uf2")
            gho.unlink()
            with redirect_stdout(io.StringIO()):
                rc = cra.main(["--workflow", str(WORKFLOW), "--downloads", str(t / "dist"),
                               "--out", str(t / "publish2"), "--github-output", str(gho)])
            self.assertEqual(rc, 1)
            self.assertFalse(gho.exists())


if __name__ == "__main__":
    unittest.main()
