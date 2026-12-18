# SPDX-License-Identifier: Apache-2.0

"""Tests for scripts/gen_sbom.py, the release's SPDX bill of materials.

The cases that matter are the ones where the SBOM would look fine and be
wrong: a project that silently drops out of the list, a revision that is a
tag and not a commit, a vendored directory that has moved, and output that
changes between two runs on the same commit.

Here rather than beside the script because host-tests runs
`python -m unittest discover -s tools -p "test_*.py"`.
"""

import io
import json
import re
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "scripts"))

import gen_sbom  # noqa: E402

COMMIT = "0123456789abcdef0123456789abcdef01234567"
CREATED = "2026-12-18T00:00:00Z"
SHA_A = "a" * 40
SHA_B = "b" * 40

MINI = f"""\
# a comment
manifest:
  group-filter:
  - -ant
  projects:
  - name: nrf
    url: https://github.com/nrfconnect/sdk-nrf
    revision: {SHA_A}
    west-commands: scripts/west-commands.yml
  - name: picolibc
    url: https://github.com/zephyrproject-rtos/picolibc
    revision: {SHA_B}
    path: modules/lib/picolibc
    userdata:
      ncs:
        upstream-url: https://example.invalid/not-a-project
        revision: not-this-one
    submodules:
    - name: nested
      path: not/a/project
  self:
    path: app
"""

PINS = {
    "ZEPHYR_SDK_VERSION": "1.0.1",
    "ZEPHYR_SDK_URL": "https://example.invalid/minimal.tar.xz",
    "ZEPHYR_SDK_SHA256": "c" * 64,
    "ARM_TOOLCHAIN_URL": "https://example.invalid/arm.tar.xz",
    "ARM_TOOLCHAIN_SHA256": "d" * 64,
}


def real_doc():
    return gen_sbom.build(
        gen_sbom.read_version(), COMMIT, CREATED,
        gen_sbom.frozen_projects(gen_sbom.FROZEN.read_text(encoding="utf-8")),
        gen_sbom.toolchain_pins(gen_sbom.WORKFLOW.read_text(encoding="utf-8")))


class ManifestTest(unittest.TestCase):
    def test_reads_top_level_projects_only(self):
        got = gen_sbom.frozen_projects(MINI)
        self.assertEqual([p["name"] for p in got], ["nrf", "picolibc"])
        self.assertEqual(got[1]["revision"], SHA_B)
        self.assertEqual(got[1]["path"], "modules/lib/picolibc")
        self.assertNotIn("path", got[0])

    def test_refuses_a_revision_that_is_not_a_commit(self):
        with self.assertRaisesRegex(gen_sbom.SbomError, "not pinned by commit"):
            gen_sbom.frozen_projects(MINI.replace(SHA_A, "v3.4.3"))

    def test_refuses_a_project_without_a_url(self):
        text = MINI.replace("    url: https://github.com/nrfconnect/sdk-nrf\n", "")
        with self.assertRaisesRegex(gen_sbom.SbomError, "no url"):
            gen_sbom.frozen_projects(text)

    def test_refuses_an_empty_manifest(self):
        with self.assertRaisesRegex(gen_sbom.SbomError, "no projects"):
            gen_sbom.frozen_projects("manifest:\n  self:\n    path: app\n")

    def test_real_manifest_matches_the_ci_lint_parser(self):
        # tools/test_ci_actions.py has its own reader of the same file. If the
        # two disagree about which projects exist, one of them is dropping
        # entries.
        text = gen_sbom.FROZEN.read_text(encoding="utf-8")
        names = [p["name"] for p in gen_sbom.frozen_projects(text)]
        listed = re.findall(r"^  - name:\s*(\S+)", text, re.M)
        self.assertEqual(names, listed)
        for must in ("nrf", "zephyr", "mcuboot", "nrfxlib", "hal_nordic"):
            self.assertIn(must, names)


class ToolchainTest(unittest.TestCase):
    def test_real_workflow_pins(self):
        pins = gen_sbom.toolchain_pins(
            gen_sbom.WORKFLOW.read_text(encoding="utf-8"))
        self.assertRegex(pins["ZEPHYR_SDK_VERSION"], r"^\d+\.\d+\.\d+$")
        self.assertIn(f"/v{pins['ZEPHYR_SDK_VERSION']}/", pins["ARM_TOOLCHAIN_URL"])

    def test_refuses_two_different_pins(self):
        text = ("      ZEPHYR_SDK_VERSION: 1.0.1\n"
                "      ZEPHYR_SDK_VERSION: 1.0.2\n")
        with self.assertRaisesRegex(gen_sbom.SbomError, "ZEPHYR_SDK_VERSION"):
            gen_sbom.toolchain_pins(text)


class BuildTest(unittest.TestCase):
    def test_document_shape(self):
        doc = gen_sbom.build("1.2.3", COMMIT, CREATED,
                             gen_sbom.frozen_projects(MINI), PINS)
        self.assertEqual(doc["spdxVersion"], "SPDX-2.3")
        self.assertEqual(doc["name"], "RadiANT-1.2.3")
        self.assertTrue(doc["documentNamespace"].endswith(f"/1.2.3/{COMMIT}"))
        by_name = {p["name"]: p for p in doc["packages"]}
        self.assertEqual(by_name["RadiANT"]["versionInfo"], "1.2.3")
        self.assertEqual(by_name["RadiANT"]["licenseDeclared"], "Apache-2.0")
        nrf = by_name["nrf"]
        self.assertEqual(nrf["versionInfo"], SHA_A)
        self.assertEqual(nrf["downloadLocation"],
                         f"git+https://github.com/nrfconnect/sdk-nrf@{SHA_A}")
        self.assertEqual(nrf["externalRefs"][0]["referenceLocator"],
                         f"pkg:github/nrfconnect/sdk-nrf@{SHA_A}")
        self.assertEqual(nrf["licenseDeclared"], "NOASSERTION")
        arm = by_name["zephyr-sdk-arm-zephyr-eabi"]
        self.assertEqual(arm["checksums"][0]["checksumValue"], "d" * 64)
        kinds = {(r["relationshipType"]) for r in doc["relationships"]}
        self.assertEqual(kinds, {"DESCRIBES", "CONTAINS", "DEPENDS_ON",
                                 "BUILD_TOOL_OF"})
        self.assertEqual(gen_sbom.check(doc), len(doc["packages"]))

    def test_same_inputs_same_bytes(self):
        a = gen_sbom.render(real_doc())
        b = gen_sbom.render(real_doc())
        self.assertEqual(a, b)
        self.assertTrue(a.endswith("}\n"))
        a.encode("ascii")

    def test_real_document_lists_every_frozen_project(self):
        doc = real_doc()
        names = {p["name"] for p in doc["packages"]}
        projects = gen_sbom.frozen_projects(
            gen_sbom.FROZEN.read_text(encoding="utf-8"))
        for p in projects:
            self.assertIn(p["name"], names)
        self.assertEqual(
            len(doc["packages"]),
            1 + len(gen_sbom.VENDORED) + len(projects) + 2)
        gen_sbom.check(doc)

    def test_refuses_a_bad_commit_or_time(self):
        projects = gen_sbom.frozen_projects(MINI)
        with self.assertRaisesRegex(gen_sbom.SbomError, "40-hex"):
            gen_sbom.build("1.2.3", "HEAD", CREATED, projects, PINS)
        with self.assertRaisesRegex(gen_sbom.SbomError, "--created"):
            gen_sbom.build("1.2.3", COMMIT, "yesterday", projects, PINS)

    def test_vendored_paths_exist(self):
        for v in gen_sbom.VENDORED:
            self.assertTrue((REPO / v["path"]).is_dir(),
                            f"{v['path']} is listed as vendored but is gone")


class CheckTest(unittest.TestCase):
    def test_refuses_a_dangling_relationship(self):
        doc = real_doc()
        doc["packages"] = [p for p in doc["packages"] if p["name"] != "zephyr"]
        with self.assertRaisesRegex(gen_sbom.SbomError, "unknown"):
            gen_sbom.check(doc)

    def test_refuses_a_git_location_at_a_tag(self):
        doc = real_doc()
        for p in doc["packages"]:
            if p["name"] == "zephyr":
                p["downloadLocation"] = "git+https://example.invalid/z@v4.4.2"
        with self.assertRaisesRegex(gen_sbom.SbomError, "not at a commit"):
            gen_sbom.check(doc)


class CliTest(unittest.TestCase):
    def run_main(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = gen_sbom.main(list(argv))
        return rc, out.getvalue(), err.getvalue()

    def test_writes_lf_json_and_checks_it(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "dist" / "sbom.spdx.json"
            rc, _, err = self.run_main("--commit", COMMIT, "--created", CREATED,
                                       "--out", str(out))
            self.assertEqual(rc, 0, err)
            raw = out.read_bytes()
            self.assertNotIn(b"\r", raw)
            self.assertEqual(json.loads(raw)["spdxVersion"], "SPDX-2.3")
            rc, text, err = self.run_main("--check", str(out))
            self.assertEqual(rc, 0, err)
            self.assertIn("OK", text)

    def test_check_fails_on_a_file_that_is_not_an_sbom(self):
        with tempfile.TemporaryDirectory() as tmp:
            bad = Path(tmp) / "x.json"
            bad.write_text("{}", encoding="utf-8")
            rc, _, err = self.run_main("--check", str(bad))
            self.assertEqual(rc, 1)
            self.assertIn("missing", err)


if __name__ == "__main__":
    unittest.main()
