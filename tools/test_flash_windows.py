# SPDX-License-Identifier: Apache-2.0

"""Run the Windows flashers against hostile file names and stub tools.

scripts/flash_uf2.ps1 and scripts/flash_ti.ps1 once let an image path reach
cmd.exe (UF2 copy, UniFlash's dslite.bat) or OpenOCD's Tcl (`program`). These
tests feed both scripts paths built from every shell metacharacter Windows
allows in a name, with `&mkdir INJECTED&` and `%OS%` inside, and check that
nothing runs and every path arrives byte for byte.

  * UF2: the bootloader volume is a temp directory passed as UF2_VOLUME (the
    script's test seam, as in test_flash_uf2.py). Unmounting is modelled by
    deleting INFO_UF2.TXT.
  * TI: a stub console exe, compiled here with Windows PowerShell's Add-Type,
    stands in for DSLite.exe and openocd.exe and logs its command line, argv,
    working directory and the files there as JSON.

LOCAL ONLY: the tests need Windows and powershell.exe, and skip elsewhere.
CI runs on Ubuntu, so they never run there.
"""

import base64
import json
import os
import shutil
import subprocess
import tempfile
import threading
import time
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
UF2_SCRIPT = REPO / "scripts" / "flash_uf2.ps1"
TI_SCRIPT = REPO / "scripts" / "flash_ti.ps1"
JLINK_SCRIPT = REPO / "scripts" / "flash_sim_jlink.ps1"

POWERSHELL = shutil.which("powershell.exe") if os.name == "nt" else None

# Every shell metacharacter a Windows file name may hold, plus two payloads:
# one that runs a command if cmd splits the name, one that changes if cmd
# expands it. `!OS!` covers delayed expansion.
HOSTILE_DIR = "h & ^ %OS% !OS! ( ) ; , ' [ ] { } $x = &mkdir INJECTED&"
HOSTILE_LEAF = "radiant %OS% & [1] {x} $y &mkdir INJECTED&"
# PowerShell 5.1 quotes a native argument only when it holds whitespace, so a
# name with none reached cmd bare: the worst case for the old UF2 copy. `;` is
# one of cmd's argument separators, so this still makes a directory.
SPACELESS_DIR = "s&mkdir;INJECTED&%OS%[2]"
SPACELESS_LEAF = "pm&mkdir;INJECTED&%OS%!OS!^(x)"

# 0x1A is the byte a text-mode `copy` stops at; NUL catches C-string handling.
IMAGE = (bytes(range(256)) + b"\x1a\x00\x1a") * 40

DSLITE_REL = Path("deskdb/content/TICloudAgent/win/ccs_base/DebugServer/bin")

STUB_CS = r"""
using System;
using System.IO;
using System.Text;

static class Stub {
    static string Q(string s) {
        var b = new StringBuilder("\"");
        foreach (char c in s) {
            if (c == '"' || c == '\\') { b.Append('\\').Append(c); }
            else if (c < 0x20 || c > 0x7e) { b.AppendFormat("\\u{0:x4}", (int)c); }
            else { b.Append(c); }
        }
        return b.Append('"').ToString();
    }

    static int Main(string[] argv) {
        var log = Environment.GetEnvironmentVariable("STUB_LOG");
        var o = new StringBuilder("{");
        o.Append("\"commandline\":").Append(Q(Environment.CommandLine));
        o.Append(",\"cwd\":").Append(Q(Environment.CurrentDirectory));
        o.Append(",\"argv\":[");
        for (int i = 0; i < argv.Length; i++) {
            if (i > 0) o.Append(',');
            o.Append(Q(argv[i]));
        }
        o.Append("],\"cwd_files\":{");
        bool first = true;
        foreach (var f in Directory.GetFiles(Environment.CurrentDirectory)) {
            if (!first) o.Append(',');
            first = false;
            o.Append(Q(Path.GetFileName(f))).Append(':')
             .Append(Q(Convert.ToBase64String(File.ReadAllBytes(f))));
        }
        o.Append("}}");
        File.WriteAllText(log, o.ToString(), new UTF8Encoding(false));
        return 0;
    }
}
"""


def run_ps(script, args, cwd, env=None, timeout=60):
    return subprocess.run(
        [POWERSHELL, "-NoProfile", "-NonInteractive", "-ExecutionPolicy",
         "Bypass", "-File", str(script), *args],
        cwd=cwd, env=env, capture_output=True, text=True, timeout=timeout,
    )


@unittest.skipIf(POWERSHELL is None, "needs Windows and powershell.exe")
class HostileNameCase(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)
        self.cwd = self.root / "cwd"
        self.cwd.mkdir()
        self.hostile = self.root / HOSTILE_DIR
        self.hostile.mkdir()
        self.injection_places = []

    def tearDown(self):
        self._tmp.cleanup()

    def assert_no_injection(self, extra=()):
        places = [self.cwd, self.root, self.hostile, Path(tempfile.gettempdir()),
                  *self.injection_places, *extra]
        for place in places:
            self.assertFalse((place / "INJECTED").exists(),
                             f"a command ran: INJECTED in {place}")


class FlashUf2HostileTest(HostileNameCase):
    def setUp(self):
        super().setUp()
        self.volume = self.root / "vol"
        self.volume.mkdir()
        self.info = self.volume / "INFO_UF2.TXT"
        self.image = self.hostile / (HOSTILE_LEAF + ".uf2")
        self.image.write_bytes(IMAGE)
        self.target = self.volume / self.image.name
        self.injection_places = [self.volume]

    def run_script(self, image, eject_seconds=1):
        env = dict(os.environ)
        env["UF2_VOLUME"] = str(self.volume)
        return run_ps(UF2_SCRIPT,
                      ["-Uf2Path", str(image), "-EjectSeconds",
                       str(eject_seconds)],
                      cwd=self.cwd, env=env)

    def test_hostile_path_copies_binary_and_runs_nothing(self):
        self.flash_and_check()

    def test_spaceless_hostile_path_copies_and_runs_nothing(self):
        spaceless = self.root / SPACELESS_DIR
        spaceless.mkdir()
        self.image = spaceless / (SPACELESS_LEAF + ".uf2")
        self.image.write_bytes(IMAGE)
        self.target = self.volume / self.image.name
        self.injection_places.append(spaceless)
        self.flash_and_check()

    def flash_and_check(self):
        self.info.write_text("UF2 Bootloader\n")
        stop = threading.Event()

        def bootloader():
            # Reboot once the whole image has landed, as a real one does.
            while not stop.is_set():
                if (self.target.exists()
                        and self.target.stat().st_size == len(IMAGE)):
                    self.info.unlink()
                    return
                time.sleep(0.02)

        thread = threading.Thread(target=bootloader)
        thread.start()
        try:
            result = self.run_script(self.image)
        finally:
            stop.set()
            thread.join()
        self.assert_no_injection()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Flashed", result.stdout)
        self.assertEqual(self.target.read_bytes(), IMAGE)
        # The leaf kept %OS% literally: cmd did not expand it.
        self.assertEqual([p.name for p in self.volume.iterdir()],
                         [self.image.name])

    def test_volume_that_never_unmounts_fails(self):
        self.info.write_text("UF2 Bootloader\n")
        result = self.run_script(self.image)
        self.assert_no_injection()
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("Nothing was flashed", result.stdout + result.stderr)
        self.assertNotIn("Flashed.", result.stdout)

    def test_missing_hostile_image_is_reported_not_run(self):
        self.info.write_text("UF2 Bootloader\n")
        missing = self.hostile / (HOSTILE_LEAF + " missing.uf2")
        result = self.run_script(missing)
        self.assert_no_injection()
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("No UF2 image", result.stdout + result.stderr)
        self.assertEqual([p.name for p in self.volume.iterdir()],
                         ["INFO_UF2.TXT"])


class FlashTiStubTest(HostileNameCase):
    stub_dir = None

    @classmethod
    def setUpClass(cls):
        if POWERSHELL is None:
            return
        cls._stub_tmp = tempfile.TemporaryDirectory()
        cls.stub_dir = Path(cls._stub_tmp.name)
        source = cls.stub_dir / "stub.cs"
        source.write_text(STUB_CS)
        exe = cls.stub_dir / "stub.exe"
        env = dict(os.environ, STUB_SRC=str(source), STUB_EXE=str(exe))
        subprocess.run(
            [POWERSHELL, "-NoProfile", "-NonInteractive", "-Command",
             "Add-Type -Path $env:STUB_SRC -OutputType ConsoleApplication "
             "-OutputAssembly $env:STUB_EXE"],
            env=env, check=True, capture_output=True, timeout=120,
        )
        cls.stub_exe = exe

    @classmethod
    def tearDownClass(cls):
        if cls.stub_dir is not None:
            cls._stub_tmp.cleanup()

    def setUp(self):
        super().setUp()
        self.uniflash = self.root / "uni & %OS%"
        bin_dir = self.uniflash / DSLITE_REL
        bin_dir.mkdir(parents=True)
        (self.uniflash / "dslite.bat").write_text(
            "@echo off\r\nmkdir BAT_RAN\r\nexit /b 1\r\n")
        self.dslite_exe = bin_dir / "DSLite.exe"
        shutil.copyfile(self.stub_exe, self.dslite_exe)
        self.openocd = self.hostile / "openocd.exe"
        shutil.copyfile(self.stub_exe, self.openocd)
        self.hex = self.hostile / (HOSTILE_LEAF + ".hex")
        self.hex.write_bytes(IMAGE)
        self.ccxml = self.hostile / (HOSTILE_LEAF + ".ccxml")
        self.ccxml.write_text("<configurations/>\n")
        self.log = self.root / "stub.json"
        self.env = dict(os.environ, STUB_LOG=str(self.log))

    def read_log(self):
        self.assertTrue(self.log.exists(), "the stub never ran")
        return json.loads(self.log.read_text(encoding="utf-8"))

    def run_ti(self, args):
        return run_ps(TI_SCRIPT, [*args, "-NoBackchannelReset"],
                      cwd=self.cwd, env=self.env)

    def test_dslite_gets_each_path_as_one_argv_entry(self):
        result = self.run_ti(["-DsLite", str(self.uniflash / "dslite.bat"),
                              "-Ccxml", str(self.ccxml),
                              "-HexPath", str(self.hex)])
        self.assert_no_injection()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        log = self.read_log()
        self.assertEqual(log["argv"], ["flash", "--config", str(self.ccxml),
                                       "-v", "-f", str(self.hex), "-u"])
        self.assertFalse((self.cwd / "BAT_RAN").exists(), "dslite.bat ran")

    def test_dslite_check_only(self):
        result = self.run_ti(["-DsLite", str(self.dslite_exe),
                              "-Ccxml", str(self.ccxml), "-CheckOnly"])
        self.assert_no_injection()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(self.read_log()["argv"],
                         ["flash", "--config", str(self.ccxml),
                          "--list-cores"])

    def test_openocd_programs_a_staged_copy(self):
        result = self.run_ti(["-UseOpenOcd", "-OpenOcd", str(self.openocd),
                              "-HexPath", str(self.hex),
                              "-Serial", "L1100TY2"])
        self.assert_no_injection()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        log = self.read_log()
        self.assertIn("program image.hex verify reset exit", log["argv"])
        self.assertIn("adapter serial L1100TY2", log["argv"])
        for arg in log["argv"]:
            self.assertNotIn("INJECTED", arg)
        stage = Path(log["cwd"])
        self.assertNotEqual(stage.resolve(), self.cwd.resolve())
        self.assertEqual(base64.b64decode(log["cwd_files"]["image.hex"]),
                         IMAGE)
        self.assertFalse(stage.exists(), "staging folder left behind")

    def test_bad_serial_refused_before_any_tool(self):
        result = self.run_ti(["-UseOpenOcd", "-OpenOcd", str(self.openocd),
                              "-HexPath", str(self.hex),
                              "-Serial", "x;shutdown"])
        self.assert_no_injection()
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("-Serial", result.stdout + result.stderr)
        self.assertFalse(self.log.exists(), "the tool ran anyway")


@unittest.skipIf(POWERSHELL is None, "needs Windows and powershell.exe")
class SavedImageTest(unittest.TestCase):
    def test_a_second_readback_does_not_overwrite_the_first(self):
        with tempfile.TemporaryDirectory() as d:
            saved = Path(d) / "before.bin"
            saved.write_bytes(IMAGE)
            # No J-Link is reached: the name given for it does not exist.
            result = run_ps(JLINK_SCRIPT, ["-ReadbackPath", str(saved), "-Serial", "1",
                                           "-JLinkExe", str(Path(d) / "none.exe")], d)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("not overwritten", " ".join((result.stdout + result.stderr).split()))
            self.assertEqual(saved.read_bytes(), IMAGE)


if __name__ == "__main__":
    unittest.main()
