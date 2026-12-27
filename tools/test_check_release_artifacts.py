# SPDX-License-Identifier: Apache-2.0

"""Tests for scripts/check_release_artifacts.py, the publish job's check.

The 2026-11-21 security review's case is the one that matters: a release-*
artifact under a different name, with a matching sidecar, used to stand in
for a required board image and pass a count-based check. Here that case, an
extra file, a missing row and a bad sum each run against fake download
directories laid out the way download-artifact (merge-multiple off) writes
them, and the real release/shipping.toml and release.yml are read so the
expected set is theirs rather than a list in this file.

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
import ship_manifest  # noqa: E402

WORKFLOW = REPO / ".github" / "workflows" / "release.yml"

MINI = """\
name: x
jobs:
  ship-a:
    env:
      SHIP_ROW: ship-a
    steps: *core-steps
  build-core:
    env:
      BOARD: b
  ship-c:
    env:
      SHIP_ROW: ship-c
  publish:
    needs:
      - ship-a
    steps:
      - run: true
"""
MINI_ROWS = {"ship-a": {}, "ship-c": {}}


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


class JobsAndRowsTest(unittest.TestCase):
    def test_the_real_manifest_has_the_nine_shipping_files(self):
        self.assertEqual(ship_manifest.artifacts(ship_manifest.load()), [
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

    def test_the_real_jobs_are_the_manifests_rows(self):
        cra.check_jobs(WORKFLOW.read_text(encoding="utf-8"), ship_manifest.load())

    def test_publisher_downloads_only_the_shipping_job_outputs(self):
        workflow = WORKFLOW.read_text(encoding="utf-8")
        rows = ship_manifest.load()
        publish = workflow.split("\n  publish:\n", 1)[1].split("\n  honest-corpus:\n", 1)[0]
        dependencies = set(re.findall(r"^      - (ship-[\w-]+)$", publish, re.M))
        sources = re.findall(r"\$\{\{ needs\.([\w-]+)\.outputs\.(artifact-id[\w-]*) \}\}", publish)
        self.assertEqual(dependencies, set(rows))
        # One output per file: artifact-id for artifact, artifact-id-ota for
        # artifact_ota.
        want = []
        for job, row in rows.items():
            want.append((job, "artifact-id"))
            if "artifact_ota" in row:
                want.append((job, "artifact-id-ota"))
                body = workflow.split(f"\n  {job}:\n", 1)[1]
                self.assertRegex(body, r"(?m)^      artifact-id-ota: \$\{\{ steps\.[\w-]+\.outputs\.artifact-id \}\}$", job)
        self.assertCountEqual(sources, want)
        download = publish.split("uses: actions/download-artifact@", 1)[1]
        download = download.split("\n      - ", 1)[0]
        self.assertIn("artifact-ids: ${{ steps.shipping.outputs.artifact-ids }}", download)
        self.assertNotRegex(download, r"(?m)^          (name|pattern):")

    def test_mini(self):
        cra.check_jobs(MINI, MINI_ROWS)

    def test_a_job_with_no_row(self):
        with self.assertRaisesRegex(cra.CheckError, "ship-c has no row"):
            cra.check_jobs(MINI, {"ship-a": {}})

    def test_a_row_with_no_job(self):
        with self.assertRaisesRegex(cra.CheckError, "ship-d has no job"):
            cra.check_jobs(MINI, {**MINI_ROWS, "ship-d": {}})

    def test_no_shipping_jobs(self):
        with self.assertRaisesRegex(cra.CheckError, "has no job"):
            cra.check_jobs(MINI.replace("ship-", "build-"), MINI_ROWS)

    def test_a_job_that_loads_another_row(self):
        with self.assertRaisesRegex(cra.CheckError, "ship-c: SHIP_ROW is"):
            cra.check_jobs(MINI.replace("SHIP_ROW: ship-c", "SHIP_ROW: ship-a"), MINI_ROWS)

    def test_a_job_that_loads_no_row(self):
        with self.assertRaisesRegex(cra.CheckError, "ship-c: SHIP_ROW is"):
            cra.check_jobs(MINI.replace("SHIP_ROW: ship-c", "BOARD: b"), MINI_ROWS)

    def test_a_job_that_loads_two_rows(self):
        with self.assertRaisesRegex(cra.CheckError, "ship-c: SHIP_ROW is"):
            cra.check_jobs(MINI.replace("      SHIP_ROW: ship-c\n",
                                        "      SHIP_ROW: ship-c\n      SHIP_ROW: ship-a\n"), MINI_ROWS)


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
    def test_end_to_end_against_the_real_manifest_and_workflow(self):
        names = ship_manifest.artifacts(ship_manifest.load())
        real = ["--manifest", str(ship_manifest.MANIFEST), "--workflow", str(WORKFLOW)]
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            for n in names:
                make_artifact(t / "dist", n)
            gho = t / "gh_output"
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = cra.main([*real, "--downloads", str(t / "dist"),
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
                rc = cra.main([*real, "--downloads", str(t / "dist"),
                               "--out", str(t / "publish2"), "--github-output", str(gho)])
            self.assertEqual(rc, 1)
            self.assertFalse(gho.exists())

            # And a manifest that does not match the jobs publishes nothing.
            (t / "dist" / "release-other.uf2").rename(t / "dist" / ("release-" + names[0]))
            short = t / "shipping.toml"
            text = ship_manifest.MANIFEST.read_text(encoding="utf-8")
            short.write_text(text[:text.index("[image.ship-sbom]")], encoding="utf-8")
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = cra.main(["--manifest", str(short), "--workflow", str(WORKFLOW),
                               "--downloads", str(t / "dist"), "--out", str(t / "publish3")])
            self.assertEqual(rc, 1)
            self.assertIn("ship-sbom has no row", buf.getvalue())
            self.assertFalse((t / "publish3").exists())


if __name__ == "__main__":
    unittest.main()
