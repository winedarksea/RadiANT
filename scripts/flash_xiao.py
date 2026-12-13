#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Flash, read back, recover and reset the nRF54LM20A on a Seeed XIAO
nRF54LM20A through the board's own SAMD11 CMSIS-DAP probe.

Why this exists: the NCS v3.4.3 toolchain bundle ships no OpenOCD, and
pyOCD 0.42 has no nRF54LM20A target (its `nrf54l` target is the L15, with a
1524 KB map). The nRF54L RRAM needs no flash algorithm, though: with
RRAMC.CONFIG.WEN set it takes plain AHB-AP writes, which is all upstream
Zephyr's OpenOCD `nrf54l_load` does. This script does the same through
pyOCD (target `nrf54l`, see _session), then reads every byte back to verify.

Usage (run with the NCS toolchain's Python, see scripts/flash_xiao.ps1):

    flash_xiao.py info
    flash_xiao.py read  --out board.bin [--start 0 --size 0x1FD000]
    flash_xiao.py flash --hex merged.hex [--erase]
    flash_xiao.py recover          # CTRL-AP ERASEALL: wipes RRAM + UICR
    flash_xiao.py reset

`--probe` picks the probe by unique id (the XIAO's USB serial, e.g.
36356CFE); with several CMSIS-DAP probes attached it is required.
"""

import argparse
import sys
import time

from intelhex import IntelHex
import logging

from pyocd.core.helpers import ConnectHelper

# The nrf54l target checks TARGETID for an L15 and logs "doesn't look like an
# nRF54L" plus a misleading "not in a secure state" for any unlocked part.
logging.getLogger("pyocd.target.family.target_nRF54L").setLevel(logging.CRITICAL)

RRAMC_BASE = 0x5004E000           # nRF54LM20A (the L15's is 0x5004B000)
RRAMC_TASKS_COMMITWRITEBUF = RRAMC_BASE + 0x008
RRAMC_READY = RRAMC_BASE + 0x400           # status register, bit0
RRAMC_CONFIG = RRAMC_BASE + 0x500
RRAMC_CONFIG_WEN_BUF1 = 0x101      # WEN=1, WRITEBUFSIZE=1 (one 128-bit line)
RRAM_SIZE = 0x1FD000               # 2036 KB
UICR_BASE = 0x00FFD000
UICR_SIZE = 0x1000

CTRL_AP = 2
CTRL_AP_RESET = 0x000
CTRL_AP_ERASEALL = 0x004
CTRL_AP_ERASEALLSTATUS = 0x008
CTRL_AP_IDR = 0x0FC
CTRL_AP_IDR_NRF54L = 0x32880000

SWD_KHZ = 4000


def ap_addr(apsel, reg):
    return (apsel << 24) | reg


def _session(probe_id, halt):
    session = ConnectHelper.session_with_chosen_probe(
        unique_id=probe_id,
        # pyOCD's nRF54L15 target, for its one fix this part needs too: the
        # AHB-AP BASE register reads "no ROM table" on the nRF54L, so the
        # generic cortex_m target finds no core. Its memory map and flash
        # algorithm (L15 sizes, L15 RRAMC address) are never used here: every
        # access below is a plain AHB-AP read or write.
        target_override="nrf54l",
        blocking=False,
        return_first=False,
        options={
            "frequency": SWD_KHZ * 1000,
            "connect_mode": "halt" if halt else "attach",
            "auto_unlock": False,
            "resume_on_disconnect": False,
        },
    )
    if session is None:
        sys.exit("no probe found (or several: pass --probe <unique id>)")
    return session


def open_session(probe_id, halt=True):
    """A full session with the core. Fails on a locked part: no AHB-AP
    access means pyOCD discovers no core ("No cores were discovered!")."""
    session = _session(probe_id, halt)
    try:
        session.open()
    except Exception as exc:  # noqa: BLE001
        session.close()
        sys.exit(f"cannot reach the core ({exc}); if `info` shows APPROTECT "
                 "engaged, run `recover` (erases everything) first")
    return session


def open_dp(probe_id):
    """Debug port only, no core discovery: works on a locked part, which is
    what CTRL-AP access (info, recover) needs."""
    session = _session(probe_id, halt=False)
    session.open(init_board=False)
    session.target.dp.connect()
    return session


def cmd_info(args):
    session = open_dp(args.probe)
    try:
        dp = session.target.dp
        print(f"probe            {session.probe.description} ({session.probe.unique_id})")
        print(f"DPIDR            0x{dp.read_dp(0):08x}")
        for ap in range(3):
            print(f"AP{ap} IDR          0x{dp.read_ap(ap_addr(ap, 0xFC)):08x}")
        idr = dp.read_ap(ap_addr(CTRL_AP, CTRL_AP_IDR))
        if idr != CTRL_AP_IDR_NRF54L:
            print("AP2 is not an nRF54L CTRL-AP")
            return
        # The AHB-AP's CSW.DeviceEn (bit 6) is the plain answer to "can the
        # debugger reach memory": 0 while APPROTECT holds (the factory image
        # ships locked) and during an ERASEALL.
        csw = dp.read_ap(ap_addr(0, 0x00))
        locked = not (csw >> 6) & 1
        print(f"AHB-AP CSW       0x{csw:08x}  "
              f"({'LOCKED: readback impossible, recover erases' if locked else 'unlocked'})")
    finally:
        session.close()
    if locked:
        return
    session = open_session(args.probe, halt=False)
    try:
        t = session.target
        print(f"FICR.INFO.PART   0x{t.read32(0x00FFC31C):08x}")
        print(f"FICR.INFO.VARIANT 0x{t.read32(0x00FFC320):08x}")
        print(f"FICR.DEVICEID    {t.read32(0x00FFC308):08x}{t.read32(0x00FFC304):08x}")
        print(f"RRAM[0], [4]     0x{t.read32(0):08x} 0x{t.read32(4):08x}")
    finally:
        session.close()


def cmd_read(args):
    # Attach, not halt, and put the core back as it was found: a backup of a
    # running bridge must not leave it stopped (resume_on_disconnect is off).
    session = open_session(args.probe, halt=False)
    try:
        t = session.target
        was_running = not t.is_halted()
        t.halt()
        try:
            read_to_file(t, args)
        finally:
            if was_running:
                t.resume()
    finally:
        session.close()


def read_to_file(t, args):
    data = bytearray()
    chunk = 0x4000
    addr, end = args.start, args.start + args.size
    while addr < end:
        n = min(chunk, end - addr)
        data += bytes(t.read_memory_block8(addr, n))
        addr += n
        print(f"\rread 0x{addr:06x}/0x{end:06x}", end="", flush=True)
    print()
    with open(args.out, "wb") as f:
        f.write(data)
    blank = data.count(0xFF) == len(data)
    print(f"wrote {len(data)} B to {args.out}{' (all 0xFF: blank)' if blank else ''}")


def recover(session):
    dp = session.target.dp
    idr = dp.read_ap(ap_addr(CTRL_AP, CTRL_AP_IDR))
    if idr != CTRL_AP_IDR_NRF54L:
        sys.exit(f"CTRL-AP IDR 0x{idr:08x} is not an nRF54L CTRL-AP; refusing to erase")
    dp.write_ap(ap_addr(CTRL_AP, CTRL_AP_ERASEALL), 0)
    dp.write_ap(ap_addr(CTRL_AP, CTRL_AP_ERASEALL), 1)
    # ERASEALLSTATUS: 0 ready, 1 ready-to-reset, 2 busy, 3 error. A fast
    # erase can pass BUSY between two polls, so READYTORESET alone ends it.
    deadline = time.monotonic() + 30
    while True:
        st = dp.read_ap(ap_addr(CTRL_AP, CTRL_AP_ERASEALLSTATUS))
        if st == 3:
            sys.exit("ERASEALL reported ERROR")
        if st == 1:
            break
        if time.monotonic() > deadline:
            sys.exit(f"ERASEALL timed out (status {st})")
        time.sleep(0.05)
    dp.write_ap(ap_addr(CTRL_AP, CTRL_AP_RESET), 2)
    time.sleep(0.01)
    dp.write_ap(ap_addr(CTRL_AP, CTRL_AP_RESET), 0)
    dp.write_ap(ap_addr(CTRL_AP, CTRL_AP_ERASEALL), 0)
    time.sleep(0.2)
    print("ERASEALL done: RRAM and UICR erased, device unlocked")


def cmd_recover(args):
    session = open_dp(args.probe)
    try:
        recover(session)
    finally:
        session.close()


def wait_ready(t):
    deadline = time.monotonic() + 1.0
    while not t.read32(RRAMC_READY) & 1:
        if time.monotonic() > deadline:
            raise RuntimeError("RRAMC never became READY")


def write_region(t, start, payload):
    # Word-aligned writes only: pad the head and tail from what is already
    # there, so bytes outside the hex image are left as they were.
    a0 = start & ~3
    a1 = (start + len(payload) + 3) & ~3
    buf = bytearray(t.read_memory_block8(a0, a1 - a0))
    buf[start - a0:start - a0 + len(payload)] = payload
    step = 0x1000
    for off in range(0, len(buf), step):
        t.write_memory_block8(a0 + off, bytes(buf[off:off + step]))
    t.write32(RRAMC_TASKS_COMMITWRITEBUF, 1)
    wait_ready(t)


def cmd_flash(args):
    ih = IntelHex(args.hex)
    segments = ih.segments()
    # An EOF-only hex parses fine with no segments; with --erase that would
    # wipe RRAM and UICR and then "verify" nothing.
    if not segments:
        sys.exit(f"{args.hex} holds no data; refusing to flash")
    for s, e in segments:
        in_rram = 0 <= s and e <= RRAM_SIZE
        in_uicr = UICR_BASE <= s and e <= UICR_BASE + UICR_SIZE
        if not (in_rram or in_uicr):
            sys.exit(f"segment 0x{s:08x}-0x{e:08x} is outside RRAM and UICR")
    if args.erase:
        session = open_dp(args.probe)
        try:
            recover(session)
        finally:
            session.close()
    session = open_session(args.probe)
    try:
        t = session.target
        t.reset_and_halt()
        t.write32(RRAMC_CONFIG, RRAMC_CONFIG_WEN_BUF1)
        total = sum(e - s for s, e in segments)
        done = 0
        t0 = time.monotonic()
        for s, e in segments:
            for cs in range(s, e, 0x8000):
                ce = min(cs + 0x8000, e)
                write_region(t, cs, ih.tobinstr(start=cs, end=ce - 1))
                done += ce - cs
                print(f"\rwrite {done}/{total} B", end="", flush=True)
        print(f"  ({total / (time.monotonic() - t0) / 1024:.1f} KB/s)")
        t.write32(RRAMC_CONFIG, 0)
        bad = 0
        for s, e in segments:
            for cs in range(s, e, 0x8000):
                ce = min(cs + 0x8000, e)
                want = ih.tobinstr(start=cs, end=ce - 1)
                got = bytes(t.read_memory_block8(cs, ce - cs))
                if got != want:
                    first = next(i for i in range(len(want)) if want[i] != got[i])
                    print(f"VERIFY FAIL at 0x{cs + first:08x}")
                    bad += 1
                    break
        if bad:
            sys.exit("verify failed")
        print(f"verified {total} B in {len(segments)} segment(s)")
        if not args.no_reset:
            t.reset()
            print("reset, running")
    finally:
        session.close()


def cmd_reset(args):
    session = open_dp(args.probe)
    try:
        # CTRL-AP RESET pulses a pin-reset-equivalent; works locked or not.
        dp = session.target.dp
        dp.write_ap(ap_addr(CTRL_AP, CTRL_AP_RESET), 2)
        time.sleep(0.01)
        dp.write_ap(ap_addr(CTRL_AP, CTRL_AP_RESET), 0)
        print("reset")
    finally:
        session.close()


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--probe", help="CMSIS-DAP unique id (the XIAO's USB serial)")
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("info")
    r = sub.add_parser("read")
    r.add_argument("--out", required=True)
    r.add_argument("--start", type=lambda x: int(x, 0), default=0)
    r.add_argument("--size", type=lambda x: int(x, 0), default=RRAM_SIZE)
    f = sub.add_parser("flash")
    f.add_argument("--hex", required=True)
    f.add_argument("--erase", action="store_true", help="ERASEALL first (also clears UICR)")
    f.add_argument("--no-reset", action="store_true")
    sub.add_parser("recover")
    sub.add_parser("reset")
    args = p.parse_args()
    {"info": cmd_info, "read": cmd_read, "flash": cmd_flash,
     "recover": cmd_recover, "reset": cmd_reset}[args.cmd](args)


if __name__ == "__main__":
    main()
