"""P5/P6 bench arm (battery plan, 2026-12-05), adapted from g1r_arm.py.

Flash the DUT (hr_transmitter #12345 at 4 Hz), wait a random 20-50 s, read it over
SWD (jlink_peek only: 200-sample power_diag run = S0, radiant_nrf_lp_stats = S1_lp,
api_stats = S2_api), run three receivers at once for --seconds (Pro Micro dongle,
TI dongle COM3 @57600, Garmin USB-m 006), then read the DUT again (S3_lp, S3_api,
S4 200-sample). No SWD during the receive window.

Usage: python p56_arm.py LABEL ARMDIR OUTDIR [--board l15|52840|5340net] [--seconds N] [--no-flash]
"""
import argparse, os, random, subprocess, time

PY = r"C:\ncs\toolchains\dcbdc366a1\opt\bin\python.exe"
REPO = r"C:\Users\Colin\ant_dongle"
G1 = os.path.join(REPO, "archive", "benchmarks", "2026-11-18-power-g1", "scripts")
PEEK = os.path.join(REPO, "scripts", "jlink_peek.ps1")
FLASH = os.path.join(REPO, "scripts", "flash_sim_jlink.ps1")
BOARDS = {
    "l15": dict(serial="001057737173", preset="nrf54l15", device="nRF54L15_M33"),
    "52840": dict(serial="SET_ME_52840_DK", preset="nrf52840", device="nRF52840_xxAA"),
    # No 52840 DK on the bench (12-06): the 5340 DK's network core stands in (52-class
    # RTC/CLOCK timebase, 0 dBm TX ceiling). Its app core must carry promisc_app_ep.
    "5340net": dict(serial="001050006310", preset="nrf5340net", device="nRF5340_xxAA_NET", flat=True),
}
# The core J-Link must report while flashing; the flash script itself does not check.
CORE = {"l15": "Cortex-M33", "52840": "Cortex-M4", "5340net": "Cortex-M33"}

ap = argparse.ArgumentParser()
ap.add_argument("label"); ap.add_argument("arm"); ap.add_argument("outdir")
ap.add_argument("--board", default="l15", choices=BOARDS)
ap.add_argument("--seconds", type=float, default=600)
ap.add_argument("--no-flash", action="store_true")
a = ap.parse_args()
B = BOARDS[a.board]
out = os.path.abspath(a.outdir); os.makedirs(out, exist_ok=True)
lab = a.label
zd = (os.path.join(r"C:\wt_bate2\build", a.arm, "zephyr") if B.get("flat") else
      os.path.join(r"C:\wt_bate2\build", a.arm, "hr_transmitter", "zephyr"))
elf = os.path.join(zd, "zephyr.elf")
plan = open(os.path.join(out, f"{lab}_plan.txt"), "a", buffering=1)


def log(m):
    line = f"{time.strftime('%H:%M:%S')} {m}"; print(line, flush=True); plan.write(line + "\n")


def ps(cmd, outfile):
    full = (f"$ErrorActionPreference = 'Stop'; $global:LASTEXITCODE = 99; "
            f"& {{ {cmd} }} 6>&1 | Out-File -Encoding ascii '{outfile}'; exit $LASTEXITCODE")
    return subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", full],
                          cwd=REPO).returncode


def peek(tag, symbol=None, samples=1, decode=False):
    cmd = (f"& '{PEEK}' -Preset {B['preset']} -Serial {B['serial']} -Samples {samples} -ElfPath '{elf}'")
    if symbol:
        cmd += f" -Symbol {symbol}"
    if decode:
        cmd += " -Decode"
    cmd += f" -Json '{os.path.join(out, f'{lab}_{tag}.json')}'"
    rc = ps(cmd, os.path.join(out, f"{lab}_{tag}_report.txt"))
    log(f"peek {tag} rc {rc}")


log(f"arm {lab} image {a.arm} board {a.board}")
if not a.no_flash:
    rc = ps(f"& '{FLASH}' -HexPath '{os.path.join(zd, 'zephyr.hex')}' -Device {B['device']} -Serial {B['serial']}",
            os.path.join(out, f"{lab}_flash.txt"))
    log(f"flash rc {rc}")
    ftxt = open(os.path.join(out, f"{lab}_flash.txt"), errors="replace").read()
    if rc != 0 or f"Found {CORE[a.board]}" not in ftxt or "Cannot connect" in ftxt:
        raise SystemExit(f"flash failed or wrong core (want {CORE[a.board]})")
off = random.uniform(20.0, 50.0); log(f"start offset {off:.1f} s"); time.sleep(off)
peek("S0", samples=200, decode=True)
peek("S1_lp", symbol="radiant_nrf_lp_stats")
peek("S2_api", symbol="api_stats")
secs = f"{a.seconds:.0f}"
common = ["--profile", "heart-rate", "--device-number", "12345", "--seconds", secs, "--expect-bpm", "120"]
rx = {}
log(f"receivers start, {secs} s")
for name, dev in (("promicro", ["--serial", "EE6986854FD72803"]),
                  ("ti", ["--port", "COM3", "--baud", "57600"]),
                  ("garmin", ["--serial", "006"])):
    fo = open(os.path.join(out, f"{lab}_verify_{name}.txt"), "w")
    rx[name] = (subprocess.Popen([PY, "-u", os.path.join(G1, "g1_verify.py")] + common + dev +
                                 ["--json", os.path.join(out, f"{lab}_verify_{name}.json")],
                                 stdout=fo, stderr=subprocess.STDOUT, cwd=REPO), fo)
    time.sleep(1.0)
for name, (p, fo) in rx.items():
    rc = p.wait(); fo.close(); log(f"verify {name} rc {rc}")
peek("S3_lp", symbol="radiant_nrf_lp_stats")
peek("S3_api", symbol="api_stats")
peek("S4", samples=200, decode=True)
log("arm done")
