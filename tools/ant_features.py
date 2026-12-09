#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Check the optional ANT features against what the dongle claims to support.

Two things nothing else here checks:

1. **Capabilities versus coverage.** `ant_capabilities_get()` reports what the
   *stack* can do; the messages `dispatch()` implements are what the *bridge*
   can do - separate lists that nothing keeps in step. A bit advertised but
   unimplemented is a trap: a host reads it, sends the message, gets
   INVALID_MESSAGE, and gives up. Walks every optional bit and probes the
   message behind it with a harmless (usually "off") configuration.

2. **Round trips.** Advanced burst, selective data updates, and event
   filtering are set/get pairs, so what went out can be read back and
   compared - the only check that catches a payload offset off by one (some
   replies lead with an index byte, some don't, and both look plausible).

    python tools/ant_features.py
    python tools/ant_features.py --port COM8      # a UART build

Nothing here opens a channel or puts anything on the air, except
`--scan-mode`, which opens a receive-only scan for a few seconds, and
`--burst-filter`, which opens a master for a few seconds and sends five
one-packet bursts (filtered burst completions must still free the bridge's
burst buffer). Exit status is 0 when
every implemented feature round-trips and every mismatch is a known one in
KNOWN_GAPS.
"""

from __future__ import annotations

import argparse
import json
import os
import sys
import time

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])

# Protocol constants come from the generated module, never from a second copy
# here (see tools/ant_wire.py, protocol/ant_wire.yaml).
#
# INVALID_SDU_MASK detaches a channel from every mask (how check_sdu() resets
# state). Encryption set/get info types don't line up: set 0 is the crypto ID,
# get 0 is the supported mode - separate constants so the asymmetry is visible
# at the call site.
import ant_sec  # noqa: E402
from ant_probe import (  # noqa: E402
    EP_OUT,
    FrameReader,
    close_device,
    frame,
    open_device,
    reset_stack,
)
from ant_scan import ANT_PLUS_FREQ, ANT_PLUS_KEY  # noqa: E402
from ant_session import wait_for_close  # noqa: E402
from ant_wire import (  # noqa: E402,F401
    ADV_BURST_MODE_DISABLE,
    ADV_BURST_MODE_ENABLE,
    ADV_BURST_MODES_FREQ_HOP,
    ADV_BURST_MODES_SIZE_8_BYTES,
    ADV_BURST_MODES_SIZE_24_BYTES,
    BURST_HEADER_CHANNEL_MASK,
    BURST_HEADER_LAST,
    CHANNEL_IN_WRONG_STATE,
    CHANNEL_TYPE_MASTER,
    ENCRYPTION_DISABLED_MODE,
    ENCRYPTION_INFO_GET_CRYPTO_ID,
    ENCRYPTION_INFO_GET_CUSTOM_USER_DATA,
    ENCRYPTION_INFO_GET_SUPPORTED_MODE,
    ENCRYPTION_INFO_SET_CRYPTO_ID,
    ENCRYPTION_INFO_SET_CUSTOM_USER_DATA,
    ENCRYPTION_INFO_SET_RNG_SEED,
    ENCRYPTION_KEY_SIZE,
    ENCRYPTION_USER_DATA_SIZE,
    EVENT_TRANSFER_TX_COMPLETED,
    EVENT_TRANSFER_TX_FAILED,
    INVALID_MESSAGE,
    INVALID_PARAMETER_PROVIDED,
    INVALID_SDU_MASK,
    MESG_CAPABILITIES_ID,
    MESG_CONFIG_ADV_BURST_ID,
    MESG_ENCRYPT_ENABLE_ID,
    MESG_EVENT_BUFFERING_CONFIG_ID,
    LIB_CONFIG_ALL_EXT_FIELDS,
    LIB_CONFIG_DEVICE_ID_ONLY,
    MESG_ANTLIB_CONFIG_ID,
    MESG_ASSIGN_CHANNEL_ID,
    MESG_BROADCAST_DATA_ID,
    MESG_BURST_DATA_ID,
    MESG_CHANNEL_ID_ID,
    MESG_CHANNEL_MESG_PERIOD_ID,
    MESG_CHANNEL_RADIO_FREQ_ID,
    MESG_CHANNEL_STATUS_ID,
    MESG_CLOSE_CHANNEL_ID,
    MESG_EVENT_FILTER_CONFIG_ID,
    MESG_EVENT_ID,
    MESG_HIGH_DUTY_SEARCH_MODE_ID,
    MESG_NETWORK_KEY_ID,
    MESG_OPEN_CHANNEL_ID,
    MESG_OPEN_RX_SCAN_MODE_ID,
    MESG_REQUEST_ID,
    MESG_RESPONSE_EVENT_ID,
    MESG_SDU_CONFIG_ID,
    MESG_SDU_SET_MASK_ID,
    MESG_SET_ENCRYPT_INFO_ID,
    MESG_SET_ENCRYPT_KEY_ID,
    MESG_UNASSIGN_CHANNEL_ID,
    RESPONSE_NO_ERROR,
)

# Capabilities byte 6, "advanced options 3": every feature in the ANT tech
# bulletin this file exists to check, plus search sharing, which predates it.
ADV3_BITS = [
    (0x01, "advanced burst"),
    (0x02, "event buffering"),
    (0x04, "event filtering"),
    (0x08, "high duty search"),
    (0x10, "active search sharing"),
    (0x20, "radio coexistence config"),
    (0x40, "selective data updates"),
    (0x80, "single channel encryption"),
]

# A capabilities reply is 7 standard bytes (max channels, max networks,
# standard/advanced/advanced 2 options, max SensRcore channels, advanced
# options 3); bytes 7 and up are extended and optional. A Garmin ANT USB-m
# answers with exactly 7, and the only byte this tool reads is [6].
MIN_CAPABILITIES_LEN = 7
FULL_CAPABILITIES_LEN = 9


def capabilities_usable(caps) -> bool:
    """True when a capabilities reply carries every byte this tool reads.

    `request()` returns an int (the refusal code) or None (no reply) when
    there is no reply body, and both are unusable, like a short reply.
    """
    return (isinstance(caps, (bytes, bytearray))
            and len(caps) >= MIN_CAPABILITIES_LEN)


# Advertised, not bridged, and staying that way (clearing the capability bit
# would make this dongle report something a real ANT USB-m does not).
KNOWN_GAPS = {
    "high duty search":
        "no ant_interface.h API on the single-chip path; sdk-ant handles 0x77 "
        "only in the nRF5340 network-processor passthrough",
    "single channel encryption":
        "the write side is behind CONFIG_ANT_DONGLE_ENCRYPTION, off by "
        "default because ANT_DLL.dll exports no encryption call for any host "
        "to reach it with (the read side is always bridged)",
    "radio coexistence config":
        "ant_coex_config_set() exists but no host API reaches it",
}

# Bridged messages no Windows host can send, recorded as fact rather than
# drift. Anything bridged-and-unreachable not named here fails the run:
# bridging a message nothing can call is dead code.
HOST_UNREACHABLE = {
    "single channel encryption":
        "ANT_DLL.dll exports 154 functions and not one of them keys a channel "
        "or enables AES-CTR, so 0x7D-0x7F are unreachable from any Windows "
        "ANT application that exists (archive/host-api/README.md). This is "
        "the argument for CONFIG_ANT_DONGLE_ENCRYPTION defaulting off",
}

# archive/host-api/ant_dll_exports.json, relative to this file rather than the
# working directory, since these tools get run from several different cwds.
HOST_API_JSON = os.path.join(
    os.path.dirname(os.path.abspath(__file__)), os.pardir,
    "archive", "host-api", "ant_dll_exports.json")


def load_host_api(path: str = HOST_API_JSON):
    """Index ANT_DLL.dll's export table by the message each call puts on the wire.

    Every Windows ANT app reaches the stick through `ANT_DLL.dll`, so its
    export table bounds what any of them can ask for by construction - turning
    "can anything reach this bridged message" from an argument into a lookup.

    Returns `{mesg_id: [export, ...]}` (`_RTO`/`_ext` variants are separate
    exports sending the same message, so the list per id matters). Returns
    None if the archive is missing - a copy of tools/ alone is supported, so
    that's a reduced check, not a failure.

    Rows with a null `mesg_id` are dropped rather than guessed at (host-local
    calls vs. messages not yet in protocol/ant_wire.yaml look the same in the
    JSON); see archive/host-api/README.md.
    """
    try:
        with open(path, encoding="utf-8") as handle:
            exports = json.load(handle)
    except OSError as exc:
        print(f"  -- no host API table at {path} ({exc.strerror}); the "
              "ANT_DLL reachability check is skipped")
        return None
    except ValueError as exc:
        print(f"  -- the host API table at {path} is not valid JSON ({exc}); "
              "the ANT_DLL reachability check is skipped")
        return None

    by_message: dict[int, list] = {}
    for export in exports:
        mesg_id = export.get("mesg_id")
        if mesg_id is not None:
            by_message.setdefault(mesg_id, []).append(export)
    return by_message


def check_host_reach(by_message, name: str, msg_id: int,
                     implemented: bool) -> list[str]:
    """Say who on a Windows host can send `msg_id`, and object if nobody can."""
    exports = by_message.get(msg_id, [])
    if exports:
        zwift = [e["name"] for e in exports if e.get("zwift_uses")]
        line = (f"     host: {', '.join(e['name'] for e in exports)} "
                f"({len(exports)} export(s))")
        line += (f"; Zwift resolves {', '.join(zwift)}" if zwift
                 else "; Zwift resolves none of them")
        print(line)
        return []

    if not implemented:
        print(f"     host: no ANT_DLL export sends 0x{msg_id:02X}, and this "
              "build does not bridge it either - consistent")
        return []

    if name in HOST_UNREACHABLE:
        print(f"     host: no ANT_DLL export sends 0x{msg_id:02X} - "
              f"known: {HOST_UNREACHABLE[name]}")
        return []

    print(f"     host: !! bridged, but no ANT_DLL export sends "
          f"0x{msg_id:02X} - no Windows application can reach it")
    return [f"{name}: bridged with no ANT_DLL entry point"]


def command(dev, reader, msg_id: int, payload: bytes, timeout: float = 2.0):
    """Send a configuration message; return its response code, or None."""
    dev.write(EP_OUT, frame(msg_id, payload))

    deadline = time.monotonic() + timeout
    while True:
        result = reader.next_frame(deadline)
        if result is None:
            return None
        got_id, body = result
        if got_id == MESG_RESPONSE_EVENT_ID and len(body) >= 3 and body[1] == msg_id:
            return body[2]


def request(dev, reader, index: int, req_id: int, timeout: float = 2.0):
    """Request a message; return its payload, or an int response code on refusal.

    `index` occupies the channel slot, which for these messages is not a channel
    at all: it is the mask number, the encryption info type, or - for advanced
    burst - 0 for capabilities and 1 for the current configuration.
    """
    dev.write(EP_OUT, frame(MESG_REQUEST_ID, bytes([index, req_id])))

    deadline = time.monotonic() + timeout
    while True:
        result = reader.next_frame(deadline)
        if result is None:
            return None
        got_id, body = result
        if got_id == req_id:
            return body
        if (got_id == MESG_RESPONSE_EVENT_ID and len(body) >= 3
                and body[1] == MESG_REQUEST_ID):
            return body[2]


def bridged(code) -> bool:
    """Did the message reach the stack, whatever the stack then said?

    An unimplemented message is refused by the dispatcher with
    INVALID_MESSAGE; anything else means it was decoded and handed on.
    """
    return code is not None and code != INVALID_MESSAGE


def check_coverage(dev, reader, adv3: int, by_message=None) -> list[str]:
    """Probe every advertised optional feature. Returns unexpected mismatches.

    Three lists have to agree: capability bits advertised, messages
    `dispatch()` implements, and entry points `ANT_DLL.dll` exports (from
    archive/host-api/ant_dll_exports.json). Advertised-and-unbridged strands a
    host that believes the bit; bridged-and-unexported is code no host reaches.
    """
    # Each probe is the "off" configuration, so an implemented message is left
    # exactly as it was found.
    probes = {
        "advanced burst": (MESG_CONFIG_ADV_BURST_ID,
                           bytes([0x00, ADV_BURST_MODE_DISABLE,
                                  ADV_BURST_MODES_SIZE_24_BYTES,
                                  0, 0, 0, 0, 0, 0])),
        "event buffering": (MESG_EVENT_BUFFERING_CONFIG_ID, bytes(6)),
        # [filler, lo, hi], Rev 5.1 sec 9.5.2.28.
        "event filtering": (MESG_EVENT_FILTER_CONFIG_ID, bytes([0x00, 0x00, 0x00])),
        "high duty search": (MESG_HIGH_DUTY_SEARCH_MODE_ID, bytes([0x00, 0x00])),
        "selective data updates": (MESG_SDU_CONFIG_ID,
                                   bytes([0x00, INVALID_SDU_MASK])),
        "single channel encryption": (MESG_ENCRYPT_ENABLE_ID,
                                      bytes([0x00, 0x00, 0x00, 0x00])),
    }

    problems = []
    print(f"\n[2/7] advertised capabilities vs bridged messages "
          f"(advanced options 3 = 0x{adv3:02X})")

    for bit, name in ADV3_BITS:
        advertised = bool(adv3 & bit)
        if name not in probes:
            # Search sharing is per-channel already; coexistence has no host
            # API to reach it. Neither is worth a false-alarm probe.
            note = KNOWN_GAPS.get(name, "not probed")
            print(f"  .  {name}: "
                  f"{'advertised' if advertised else 'not advertised'} ({note})")
            continue

        msg_id, payload = probes[name]
        code = command(dev, reader, msg_id, payload)
        implemented = bridged(code)

        if advertised and implemented:
            verdict, mark = "advertised, bridged", "OK"
        elif not advertised and not implemented:
            verdict, mark = "not advertised, not bridged", "OK"
        elif advertised and not implemented:
            if name in KNOWN_GAPS:
                verdict, mark = f"advertised, NOT bridged - known: {KNOWN_GAPS[name]}", "--"
            else:
                verdict, mark = "advertised but NOT bridged - a host that " \
                                "believes the bit will stall here", "!!"
                problems.append(f"{name}: advertised, unimplemented")
        else:
            verdict, mark = ("bridged but not advertised - harmless, though no "
                             "host will ever send it", "--")

        print(f"  {mark} {name} (0x{msg_id:02X}): {verdict}")

        if by_message is not None:
            problems += check_host_reach(by_message, name, msg_id, implemented)

    return problems


def check_adv_burst(dev, reader) -> list[str]:
    """Set an advanced burst configuration and read it back."""
    print("\n[3/7] advanced burst round trip (0x78)")
    problems = []

    caps = request(dev, reader, 0, MESG_CONFIG_ADV_BURST_ID)
    if isinstance(caps, (int, type(None))):
        print(f"  FAIL: capabilities request refused ({caps})")
        return ["advanced burst: capabilities unreadable"]
    print(f"  OK: supported = {caps.hex()} "
          f"(max packet size code {caps[0]}, modes 0x{caps[1]:02X})")
    # The core and stub backends send 8-byte packets on air and advertise that
    # (ANT Message Protocol and Usage Rev 5.1, local copy, hash unverified:
    # sec 9.5.7.7 p.123, sec 9.5.2.27 pp.82-83). Anything else is a regression.
    if caps[0] != ADV_BURST_MODES_SIZE_8_BYTES:
        print(f"  FAIL: capabilities report packet size code {caps[0]}; "
              f"expected {ADV_BURST_MODES_SIZE_8_BYTES} (8-byte packets on air)")
        problems.append("advanced burst: capabilities advertise a packet size other than 8 bytes")
    else:
        print("  OK: capabilities advertise 8-byte packets")

    wanted = bytes([ADV_BURST_MODE_ENABLE, ADV_BURST_MODES_SIZE_24_BYTES,
                    0x00, 0, 0, ADV_BURST_MODES_FREQ_HOP, 0, 0])
    code = command(dev, reader, MESG_CONFIG_ADV_BURST_ID, bytes([0x00]) + wanted)
    if code != RESPONSE_NO_ERROR:
        print(f"  FAIL: configuration refused, code {code}")
        return ["advanced burst: set refused"]
    print("  OK: 24-byte blocks accepted (fragmented into 8-byte packets on air), "
          "frequency hopping optional")

    got = request(dev, reader, 1, MESG_CONFIG_ADV_BURST_ID)
    if isinstance(got, (int, type(None))):
        print(f"  FAIL: configuration request refused ({got})")
        problems.append("advanced burst: config unreadable")
    else:
        # Reply drops the enable byte the command carried.
        print(f"  .  read back {got.hex()}")
        if got[0] != wanted[1] or got[1] != wanted[2] or got[4] != wanted[5]:
            print(f"  FAIL: expected size={wanted[1]} required={wanted[2]} "
                  f"optional={wanted[5]}, got size={got[0]} required={got[1]} "
                  f"optional={got[4]}")
            problems.append("advanced burst: readback does not match")
        else:
            print("  OK: readback matches what was set")

    # Leave the stack as it was found - advanced burst is off by default.
    command(dev, reader, MESG_CONFIG_ADV_BURST_ID,
            bytes([0x00, ADV_BURST_MODE_DISABLE, ADV_BURST_MODES_SIZE_24_BYTES,
                   0, 0, 0, 0, 0, 0]))
    return problems


def check_sdu(dev, reader) -> list[str]:
    """Set two selective-data-update masks and read both back."""
    print("\n[4/7] selective data update round trip (0x7B, 0x7A)")
    problems = []

    masks = {
        0: bytes([0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08]),
        1: bytes([0xF0, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7]),
    }

    for index, mask in masks.items():
        code = command(dev, reader, MESG_SDU_SET_MASK_ID, bytes([index]) + mask)
        if code != RESPONSE_NO_ERROR:
            # A stack with fewer mask slots than this is not a bridge fault.
            print(f"  -- mask {index}: stack refused the set, code {code}")
            continue

        got = request(dev, reader, index, MESG_SDU_SET_MASK_ID)
        if isinstance(got, (int, type(None))):
            print(f"  FAIL: mask {index} unreadable ({got})")
            problems.append(f"sdu: mask {index} unreadable")
            continue

        # An off-by-one shows up here as the index byte carrying mask[0] and
        # the mask sliding down.
        if len(got) < 9:
            print(f"  FAIL: mask {index} reply is {len(got)} bytes, want 9: {got.hex()}")
            problems.append(f"sdu: mask {index} reply truncated")
        elif got[0] != index:
            print(f"  FAIL: mask {index} reply leads with 0x{got[0]:02X}, "
                  f"not the index: {got.hex()}")
            problems.append(f"sdu: mask {index} reply misframed")
        elif got[1:9] != mask:
            print(f"  FAIL: mask {index} read back {got[1:9].hex()}, "
                  f"set {mask.hex()}")
            problems.append(f"sdu: mask {index} readback does not match")
        else:
            print(f"  OK: mask {index} = {mask.hex()}, read back identically")

    # Attach a mask to a channel and detach it again. There is no request for
    # this one, so all it proves is that the message is accepted.
    if command(dev, reader, MESG_SDU_CONFIG_ID, bytes([0x00, 0x01])) == RESPONSE_NO_ERROR:
        print("  OK: channel 0 attached to mask 1")
    else:
        print("  -- channel 0 could not be attached to mask 1")
    if command(dev, reader, MESG_SDU_CONFIG_ID,
               bytes([0x00, INVALID_SDU_MASK])) == RESPONSE_NO_ERROR:
        print("  OK: channel 0 detached again")
    else:
        problems.append("sdu: channel could not be detached")
        print("  FAIL: channel 0 could not be detached")

    return problems


def check_event_filter(dev, reader) -> list[str]:
    """Set an event filter and read it back."""
    print("\n[5/7] event filter round trip (0x79)")

    # The spec form, [filler, lo, hi] (Rev 5.1 sec 9.5.2.28). Until
    # 2026-11-11 this sent [lo, hi]; a Garmin USB-m read that as filler 0x06
    # and answered 0000f1 on readback. RadiANT still takes the two-byte form
    # (the committed transcripts send it), so only the Garmin could tell.
    wanted = 0x0006
    code = command(dev, reader, MESG_EVENT_FILTER_CONFIG_ID,
                   bytes([0x00, wanted & 0xFF, wanted >> 8]))
    if code != RESPONSE_NO_ERROR:
        print(f"  FAIL: filter refused, code {code}")
        return ["event filter: set refused"]

    got = request(dev, reader, 0, MESG_EVENT_FILTER_CONFIG_ID)
    problems = []
    if isinstance(got, (int, type(None))):
        print(f"  FAIL: filter unreadable ({got})")
        problems.append("event filter: unreadable")
    elif len(got) < 3 or (got[1] | (got[2] << 8)) != wanted:
        print(f"  FAIL: read back {got.hex()}, expected filter 0x{wanted:04X}")
        problems.append("event filter: readback does not match")
    else:
        print(f"  OK: filter 0x{wanted:04X} set and read back")

    # Filtering nothing is the default; leave it that way.
    command(dev, reader, MESG_EVENT_FILTER_CONFIG_ID, bytes([0x00, 0x00, 0x00]))
    return problems


# The burst-filter check's master. Not ANT+: network 0 (the public key), an RF
# away from 57 and 66, and a device number nothing on the bench uses, so its
# few seconds on the air land on nobody's loss figures.
BURST_FILTER_CH = 0
BURST_FILTER_RF = 70
BURST_FILTER_DEVICE = 61234
BURST_FILTER_PERIOD = 8192
# The bridge's burst buffers (BURST_BUFS in apps/common/ant_serial_bridge.c,
# 2 on radiant_ant builds). Two more bursts than buffers is the fewest that runs a
# leaking bridge out and then shows the stall.
BURST_FILTER_BUFS = 2
# A leaked buffer stalls the dispatcher 1000 ms in k_sem_take() before it
# answers TRANSFER_IN_PROGRESS; anything later than this is that stall.
BURST_FILTER_LATE_S = 0.8
# Bit N filters code N+1 (docs: ANT event filter provenance), so
# TRANSFER_TX_COMPLETED (5) and TRANSFER_TX_FAILED (6) are bits 4 and 5.
BURST_FILTER_MASK = ((1 << (EVENT_TRANSFER_TX_COMPLETED - 1))
                     | (1 << (EVENT_TRANSFER_TX_FAILED - 1)))


def _burst_and_status(dev, reader, ch: int, window: float) -> dict:
    """Send a one-packet burst, then a channel status request behind it.

    The bridge handles host messages in order, so the status reply cannot
    overtake the burst: its latency is how long the burst held the
    dispatcher, which is the 1000 ms stall when no buffer is free. Reads for
    at least `window` seconds, and until the status reply arrives.
    """
    header = (ch & BURST_HEADER_CHANNEL_MASK) | BURST_HEADER_LAST
    t0 = time.monotonic()
    dev.write(EP_OUT, frame(MESG_BURST_DATA_ID, bytes([header]) + bytes(8)))
    dev.write(EP_OUT, frame(MESG_REQUEST_ID,
                            bytes([ch, MESG_CHANNEL_STATUS_ID])))
    out = {"done": None, "done_s": None, "refused": [], "status_s": None}
    end = t0 + window
    hard_end = t0 + max(window, 3.0)
    while True:
        now = time.monotonic()
        if now >= hard_end or (now >= end and out["status_s"] is not None):
            return out
        stop = end if out["status_s"] is not None else hard_end
        result = reader.next_frame(min(stop, now + 0.2))
        if result is None:
            continue
        got_id, body = result
        t = time.monotonic() - t0
        if got_id == MESG_CHANNEL_STATUS_ID and out["status_s"] is None:
            out["status_s"] = t
        elif got_id == MESG_RESPONSE_EVENT_ID and len(body) >= 3:
            if body[1] == MESG_BURST_DATA_ID:
                out["refused"].append(body[2])
            elif (body[0] == ch and body[1] == MESG_EVENT_ID
                    and body[2] in (EVENT_TRANSFER_TX_COMPLETED,
                                    EVENT_TRANSFER_TX_FAILED)
                    and out["done"] is None):
                out["done"], out["done_s"] = body[2], t


def check_burst_filter(dev, reader) -> list[str]:
    """Filtered burst completions must still free the bridge's burst buffer.

    radiant_ant_on_message() releases the buffer on TRANSFER_TX_COMPLETED/FAILED
    and only then honours the host's event filter. Swap the two and every
    filtered completion leaks a buffer: after BURST_BUFS bursts the next one
    stalls 1000 ms and fails TRANSFER_IN_PROGRESS, and so does every one
    after it until a reset. No ztest builds the bridge, so this is the check.

    Opens a master and transmits (a one-packet burst with no slave fails,
    which releases the buffer just the same), so it is opt-in.
    """
    print("\n[burst-filter] filtered burst completions still free the "
          "burst buffer")
    ch = BURST_FILTER_CH
    setup = [
        (MESG_ASSIGN_CHANNEL_ID, bytes([ch, CHANNEL_TYPE_MASTER, 0]),
         "assign master"),
        (MESG_CHANNEL_ID_ID, bytes([ch, BURST_FILTER_DEVICE & 0xFF,
                                    BURST_FILTER_DEVICE >> 8, 1, 1]),
         "channel id"),
        (MESG_CHANNEL_MESG_PERIOD_ID, bytes([ch, BURST_FILTER_PERIOD & 0xFF,
                                             BURST_FILTER_PERIOD >> 8]),
         "period"),
        (MESG_CHANNEL_RADIO_FREQ_ID, bytes([ch, BURST_FILTER_RF]), "RF"),
        (MESG_OPEN_CHANNEL_ID, bytes([ch]), "open"),
    ]
    problems: list[str] = []
    try:
        for msg_id, payload, name in setup:
            code = command(dev, reader, msg_id, payload)
            if code != RESPONSE_NO_ERROR:
                print(f"  FAIL: {name} refused, code {code}")
                return [f"burst filter: {name} refused"]

        # Control, filter 0: how long one burst takes to finish here sets
        # the spacing below, so a healthy bridge always has its buffers back
        # before the next burst.
        control = _burst_and_status(dev, reader, ch, 5.0)
        if control["refused"]:
            print(f"  -- SKIP: unfiltered burst refused, codes "
                  f"{control['refused']}")
            return []
        if control["done"] is None:
            print("  -- SKIP: unfiltered burst never completed or failed, "
                  "so there is no completion to filter")
            return []
        took = control["done_s"]
        spacing = max(3.0 * took, 0.5)
        print(f"  OK: unfiltered burst ended in event {control['done']} after "
              f"{took * 1000:.0f} ms; filtered bursts {spacing * 1000:.0f} ms "
              f"apart")

        code = command(dev, reader, MESG_EVENT_FILTER_CONFIG_ID,
                       bytes([0x00, BURST_FILTER_MASK & 0xFF,
                              BURST_FILTER_MASK >> 8]))
        if code != RESPONSE_NO_ERROR:
            print(f"  FAIL: filter 0x{BURST_FILTER_MASK:04X} refused, "
                  f"code {code}")
            return ["burst filter: event filter refused"]

        leaked_events = 0
        for i in range(BURST_FILTER_BUFS + 2):
            r = _burst_and_status(dev, reader, ch, spacing)
            late = r["status_s"] is None or r["status_s"] > BURST_FILTER_LATE_S
            status = ("no status reply" if r["status_s"] is None
                      else f"status after {r['status_s'] * 1000:.0f} ms")
            if r["done"] is not None:
                leaked_events += 1
            if r["refused"] or late:
                print(f"  FAIL: burst {i + 1}: refused {r['refused']}, "
                      f"{status} - a filtered completion kept its buffer")
                problems.append(f"burst filter: burst {i + 1} stalled or "
                                f"refused (buffer leaked)")
            else:
                print(f"  OK: burst {i + 1} accepted, {status}")
        if leaked_events:
            print(f"  FAIL: {leaked_events} filtered completion(s) reached "
                  f"the host")
            problems.append("burst filter: filtered completions delivered")
        elif not problems:
            print(f"  OK: {BURST_FILTER_BUFS + 2} filtered bursts, no stall, "
                  f"no completion delivered")
        return problems
    finally:
        command(dev, reader, MESG_EVENT_FILTER_CONFIG_ID,
                bytes([0x00, 0x00, 0x00]))
        if (command(dev, reader, MESG_CLOSE_CHANNEL_ID, bytes([ch]))
                == RESPONSE_NO_ERROR and wait_for_close(reader, ch)):
            command(dev, reader, MESG_UNASSIGN_CHANNEL_ID, bytes([ch]))
        else:
            reset_stack(dev, reader)


def check_lib_config(dev, reader) -> list[str]:
    """Set lib config 0xE0 then 0x80 and read back 0x80, not 0xE0.

    MESG_ANTLIB_CONFIG sets the value; it does not OR into it. Until
    2026-11-11 RadiANT accumulated, so a host that narrowed 0xE0 to 0x80
    kept getting RSSI and timestamps it had not asked for.
    """
    print("\n[6/7] lib config replaces, not accumulates (0x6E)")
    problems = []
    for value in (LIB_CONFIG_ALL_EXT_FIELDS, LIB_CONFIG_DEVICE_ID_ONLY):
        code = command(dev, reader, MESG_ANTLIB_CONFIG_ID, bytes([0x00, value]))
        if code != RESPONSE_NO_ERROR:
            print(f"  FAIL: lib config 0x{value:02X} refused, code {code}")
            problems.append("lib config: set refused")
            break
    else:
        got = request(dev, reader, 0, MESG_ANTLIB_CONFIG_ID)
        if isinstance(got, (int, type(None))):
            # Not every stick answers a request for 0x6E; the on-air check
            # in --scan-mode covers those.
            print(f"  -- lib config not requestable ({got})")
        elif len(got) < 2 or got[1] != LIB_CONFIG_DEVICE_ID_ONLY:
            print(f"  FAIL: 0xE0 then 0x80 read back {got.hex()}, want 0x80")
            problems.append("lib config: accumulates instead of replacing")
        else:
            print("  OK: 0xE0 then 0x80 reads back 0x80")
    command(dev, reader, MESG_ANTLIB_CONFIG_ID, bytes([0x00, 0x00]))
    return problems


def check_scan_mode(dev, reader, seconds: float) -> list[str]:
    """Open Rx Scan Mode (0x5B) on a configured channel 0, then read it back.

    Rev 5.1 sec 9.5.4.5: scan mode opens channel 0 as the host already
    assigned and configured it. Before 2026-11-11 RadiANT reassigned it as a
    wildcard slave on network 0 at RF 66 and heard nothing on the ANT+ band.
    Also checks lib config 0xE0 then 0x80 on the air: every broadcast must
    carry only the 4-byte channel ID tail (flag 0x80; 14 bytes with the
    channel byte).

    This one puts a receiver on the air (receive only, nothing transmitted),
    which is why it is opt-in. It needs an ANT+ sensor in range to say more
    than "the readback held".
    """
    print(f"\n[scan] Open Rx Scan Mode keeps channel 0's setup (0x5B), "
          f"{seconds:.0f} s")
    problems = []
    setup = [
        (MESG_NETWORK_KEY_ID, bytes([0]) + ANT_PLUS_KEY, "network key"),
        (MESG_ASSIGN_CHANNEL_ID, bytes([0, 0x00, 0x00]), "assign channel 0"),
        (MESG_CHANNEL_ID_ID, bytes([0, 0, 0, 0, 0]), "wildcard channel id"),
        (MESG_CHANNEL_RADIO_FREQ_ID, bytes([0, ANT_PLUS_FREQ]), "RF 57"),
        (MESG_ANTLIB_CONFIG_ID, bytes([0x00, LIB_CONFIG_ALL_EXT_FIELDS]),
         "lib config 0xE0"),
        (MESG_ANTLIB_CONFIG_ID, bytes([0x00, LIB_CONFIG_DEVICE_ID_ONLY]),
         "lib config 0x80"),
        (MESG_OPEN_RX_SCAN_MODE_ID, bytes([0x00]), "open rx scan mode"),
    ]
    for msg_id, payload, name in setup:
        code = command(dev, reader, msg_id, payload)
        if code != RESPONSE_NO_ERROR:
            print(f"  FAIL: {name} refused, code {code}")
            reset_stack(dev, reader)
            return [f"scan mode: {name} refused"]

    got = request(dev, reader, 0, MESG_CHANNEL_RADIO_FREQ_ID)
    if isinstance(got, (int, type(None))) or len(got) < 2:
        print(f"  -- RF not requestable ({got})")
    elif got[1] != ANT_PLUS_FREQ:
        print(f"  FAIL: channel 0 RF reads back {got[1]}, set {ANT_PLUS_FREQ}")
        problems.append("scan mode: channel 0 RF not kept")
    else:
        print(f"  OK: channel 0 RF reads back {ANT_PLUS_FREQ} in scan mode")

    heard = {}
    wrong_tail = 0
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        result = reader.next_frame(min(deadline, time.monotonic() + 1.0))
        if result is None:
            continue
        msg_id, body = result
        if msg_id != MESG_BROADCAST_DATA_ID:
            continue
        # [channel, d0..d7, flag 0x80, dev lo, dev hi, type, trans]: 14.
        if len(body) == 14 and body[9] == LIB_CONFIG_DEVICE_ID_ONLY:
            key = (body[10] | (body[11] << 8), body[12])
            heard[key] = heard.get(key, 0) + 1
        else:
            wrong_tail += 1
            if wrong_tail <= 3:
                print(f"  !! broadcast without the 0x80 tail: {body.hex()}")
    for (number, dtype), count in sorted(heard.items()):
        print(f"  heard #{number} type {dtype & 0x7F}: {count} broadcasts")
    if wrong_tail:
        print(f"  FAIL: {wrong_tail} broadcasts without exactly the 0x80 tail")
        problems.append("scan mode: lib config 0x80 not honoured on the air")
    elif not heard:
        print("  -- nothing heard (no ANT+ sensor in range?)")
    else:
        print(f"  OK: {len(heard)} sensor(s), every broadcast carries only "
              "the channel ID")

    # Scan mode owns the radio until a reset; leave the stick as found.
    reset_stack(dev, reader)
    return problems


def check_scan_mode_keyed(dev, reader) -> list[str]:
    """Open Rx Scan Mode (0x5B) on a keyed channel 0 keeps its security.

    Review 2026-11-21: 0x5B used to unassign and reassign a configured
    channel 0, which released its keys and policy. The scan then delivered
    the host's secured page range unverified under X_AUTH | DROP_UNVER, while
    0x5B answered NO_ERROR. Keys channel 0 through 0xF2/0xF1/0xF3, sends 0x5B,
    and reads 0xF4 back: the key, the epoch and the switches must survive.

    Skipped with a notice on an image without the RadiANT security messages
    (0xF2 refused), which is every stock stick and the shipping default.
    """
    print("\n[scan-sec] Open Rx Scan Mode keeps channel 0's security (0x5B)")
    switches = ant_sec.SW_AUTH | ant_sec.SW_DROP_UNVER
    epoch = 1
    # A key needs a non-zero device number: it is bound into the KDF. And
    # 0xF3 needs a period the host set (0x43): firmware since 2026-11-24
    # refuses an epoch on the assign default.
    setup = [
        (MESG_NETWORK_KEY_ID, bytes([0]) + ANT_PLUS_KEY, "network key"),
        (MESG_ASSIGN_CHANNEL_ID, bytes([0, 0x00, 0x00]), "assign channel 0"),
        (MESG_CHANNEL_ID_ID, bytes([0, 0x34, 0x12, 0, 0]), "channel id"),
        (MESG_CHANNEL_MESG_PERIOD_ID, bytes([0, 0x00, 0x20]), "period 8192"),
        (MESG_CHANNEL_RADIO_FREQ_ID, bytes([0, ANT_PLUS_FREQ]), "RF 57"),
    ]
    for msg_id, payload, name in setup:
        code = command(dev, reader, msg_id, payload)
        if code != RESPONSE_NO_ERROR:
            print(f"  FAIL: {name} refused, code {code}")
            reset_stack(dev, reader)
            return [f"scan mode keyed: {name} refused"]

    code = command(dev, reader, ant_sec.MESG_SET_KEY,
                   ant_sec.encode_set_key(0, bytes(range(16))))
    if code != RESPONSE_NO_ERROR:
        print(f"  -- skipped: 0xF2 answered {code} (no RadiANT security "
              "messages in this image)")
        reset_stack(dev, reader)
        return []

    keying = [
        (ant_sec.MESG_CONFIG, ant_sec.encode_config(0, switches, 2), "0xF1"),
        (ant_sec.MESG_EPOCH, ant_sec.encode_epoch(0, epoch), "0xF3"),
        (MESG_OPEN_RX_SCAN_MODE_ID, bytes([0x00]), "open rx scan mode"),
    ]
    for msg_id, payload, name in keying:
        code = command(dev, reader, msg_id, payload)
        if code != RESPONSE_NO_ERROR:
            print(f"  FAIL: {name} refused, code {code}")
            reset_stack(dev, reader)
            return [f"scan mode keyed: {name} refused"]

    problems = []
    got = request(dev, reader, 0, ant_sec.MESG_STATUS)
    try:
        if isinstance(got, (int, type(None))):
            raise ValueError(f"request answered {got}")
        st = ant_sec.decode_status(got)
    except ValueError as e:
        print(f"  FAIL: 0xF4 after 0x5B did not decode ({e})")
        reset_stack(dev, reader)
        return ["scan mode keyed: no status after 0x5B"]

    if st.state_flags is not None and not st.armed:
        print("  FAIL: channel 0 is no longer keyed and armed after 0x5B "
              f"(state 0x{st.state_flags:02X})")
        problems.append("scan mode keyed: key or epoch lost")
    if st.switches != switches or st.epoch != epoch:
        print(f"  FAIL: after 0x5B switches="
              f"{ant_sec.switches_str(st.switches)} epoch={st.epoch}, set "
              f"{ant_sec.switches_str(switches)} epoch={epoch}")
        problems.append("scan mode keyed: policy lost")
    if not problems:
        print(f"  OK: still {ant_sec.switches_str(st.switches)} at epoch "
              f"{st.epoch}" + ("" if st.state_flags is None else ", armed")
              + " in scan mode")

    reset_stack(dev, reader)
    return problems


def check_scan_mode_no_id(dev, reader) -> list[str]:
    """Open Rx Scan Mode (0x5B) on an assigned channel 0 with no channel ID.

    Review 2026-11-22: 171b52c changed 0x5B on an assigned channel 0 to set
    only its extended byte in place, and stopped setting a channel ID. A host
    that assigned channel 0 and sent no 0x51 then got 0x5B refused with
    CHANNEL_ID_NOT_SET (0x18) instead of a wildcard scan. The bridge now
    re-applies the ID it reads back, so 0x5B must answer NO_ERROR.
    """
    print("\n[scan-noid] Open Rx Scan Mode on channel 0 with no channel ID "
          "(0x5B)")
    setup = [
        (MESG_NETWORK_KEY_ID, bytes([0]) + ANT_PLUS_KEY, "network key"),
        (MESG_ASSIGN_CHANNEL_ID, bytes([0, 0x00, 0x00]), "assign channel 0"),
        (MESG_CHANNEL_RADIO_FREQ_ID, bytes([0, ANT_PLUS_FREQ]), "RF 57"),
        (MESG_OPEN_RX_SCAN_MODE_ID, bytes([0x00]), "open rx scan mode"),
    ]
    for msg_id, payload, name in setup:
        code = command(dev, reader, msg_id, payload)
        if code != RESPONSE_NO_ERROR:
            print(f"  FAIL: {name} refused, code {code}")
            reset_stack(dev, reader)
            return [f"scan mode no id: {name} refused"]
    print("  OK: 0x5B opened a scan on a channel 0 the host gave no ID")

    # Scan mode owns the radio until a reset; leave the stick as found.
    reset_stack(dev, reader)
    return []


def check_encryption(dev, reader) -> list[str]:
    """Read the encryption capability, and round-trip the writes if they are in.

    Read side is always bridged; writes are behind CONFIG_ANT_DONGLE_ENCRYPTION
    and off in a shipping image, so absent writes is a result, not a failure.
    """
    print("\n[7/7] encryption (0x7D–0x7F)")

    got = request(dev, reader, ENCRYPTION_INFO_GET_SUPPORTED_MODE,
                  MESG_ENCRYPT_ENABLE_ID)
    if isinstance(got, (int, type(None))):
        print(f"  -- supported-mode request refused ({got})")
        return []
    if len(got) < 2 or got[0] != ENCRYPTION_INFO_GET_SUPPORTED_MODE:
        print(f"  FAIL: reply {got.hex()} does not lead with the info type")
        return ["encryption: reply misframed"]
    print(f"  OK: reply {got.hex()} (info type echoed, supported mode 0x{got[1]:02X})")

    # Does this build carry the write side? Setting the crypto ID is the
    # cheapest way to ask, and it is also the one write that can be read back.
    wanted_id = bytes([0xDE, 0xAD, 0xBE, 0xEF])
    code = command(dev, reader, MESG_SET_ENCRYPT_INFO_ID,
                   bytes([ENCRYPTION_INFO_SET_CRYPTO_ID]) + wanted_id)
    if not bridged(code):
        print("  -- writes are not compiled in "
              "(CONFIG_ANT_DONGLE_ENCRYPTION=n, the shipping default)")
        return []
    if code != RESPONSE_NO_ERROR:
        print(f"  FAIL: crypto ID refused, code {code}")
        return ["encryption: crypto ID set refused"]

    problems = []
    got = request(dev, reader, ENCRYPTION_INFO_GET_CRYPTO_ID,
                  MESG_ENCRYPT_ENABLE_ID)
    if isinstance(got, (int, type(None))):
        print(f"  FAIL: crypto ID unreadable ({got})")
        problems.append("encryption: crypto ID unreadable")
    elif len(got) < 5 or got[0] != ENCRYPTION_INFO_GET_CRYPTO_ID:
        print(f"  FAIL: crypto ID reply {got.hex()} is misframed")
        problems.append("encryption: crypto ID reply misframed")
    elif got[1:5] != wanted_id:
        print(f"  FAIL: crypto ID read back {got[1:5].hex()}, set {wanted_id.hex()}")
        problems.append("encryption: crypto ID readback does not match")
    else:
        print(f"  OK: crypto ID {wanted_id.hex()} set and read back")

    # Custom user data (1 info-type byte + 19 payload) is the longest message a
    # *host* sends, but NOT the longest the parser sees - MAX_SIZE_VALUE is 38
    # (src/usb_ant_class.c), sized for advanced-burst/extended-receive traffic.
    # Sizing the body buffer from 20 instead makes handle_burst() reject every
    # 24-byte burst packet.
    wanted_data = bytes(range(1, ENCRYPTION_USER_DATA_SIZE + 1))
    code = command(dev, reader, MESG_SET_ENCRYPT_INFO_ID,
                   bytes([ENCRYPTION_INFO_SET_CUSTOM_USER_DATA]) + wanted_data)
    if code != RESPONSE_NO_ERROR:
        print(f"  -- custom user data refused, code {code}")
    else:
        got = request(dev, reader, ENCRYPTION_INFO_GET_CUSTOM_USER_DATA,
                      MESG_ENCRYPT_ENABLE_ID)
        if isinstance(got, (int, type(None))) or len(got) < 20:
            print(f"  FAIL: custom user data unreadable ({got})")
            problems.append("encryption: user data unreadable")
        elif got[1:20] != wanted_data:
            print(f"  FAIL: user data read back {got[1:20].hex()}")
            problems.append("encryption: user data readback does not match")
        else:
            print(f"  OK: {ENCRYPTION_USER_DATA_SIZE} bytes of custom user data "
                  "set and read back")

    # A key has no getter, so all this proves is that the message is decoded
    # and the stack takes it.
    code = command(dev, reader, MESG_SET_ENCRYPT_KEY_ID,
                   bytes([0x00]) + bytes(ENCRYPTION_KEY_SIZE))
    print(f"  {'OK' if code == RESPONSE_NO_ERROR else '--'}: 128-bit key at "
          f"index 0, code {code}")

    # An RNG seed is refused on purpose - no size for it is documented.
    code = command(dev, reader, MESG_SET_ENCRYPT_INFO_ID,
                   bytes([ENCRYPTION_INFO_SET_RNG_SEED]) + bytes(4))
    if code == INVALID_MESSAGE:
        print("  OK: RNG seed refused, as intended")
    else:
        print(f"  -- RNG seed answered {code}, expected INVALID_MESSAGE")

    # Leave every channel unencrypted, whatever this build started with.
    for ch in range(8):
        command(dev, reader, MESG_ENCRYPT_ENABLE_ID,
                bytes([ch, ENCRYPTION_DISABLED_MODE, 0x00, 0x00]))
    print("  OK: encryption disabled on all eight channels")
    return problems


def check_radiant_security(dev, reader) -> list[str]:
    """Probe the RadiANT security messages, 0xF1-0xF4.

    NOT ANT protocol - a stock ANT stick correctly answers INVALID_MESSAGE to
    all four, so an absent family is a result, not a failure.

    Structured to leave the device as found: 0xF1 with no switches is last,
    since a probe leaving a channel transforming would corrupt later tests.
    """
    print("\n[sec] RadiANT security (0xF1-0xF4)")

    ch = 0

    # 0xF4 first: read arm, harmless, tells us if the family is compiled in
    # without writing anything.
    got = request(dev, reader, ch, ant_sec.MESG_STATUS)
    if isinstance(got, (int, type(None))):
        print(f"  -- not compiled in (CONFIG_RADIANT_SEC_HOST_MESSAGES=n, "
              f"the shipping default); status request answered {got}")
        return []
    # The oldest versioned layout is still accepted: the length says which
    # fields a reply carries (the version stays 1 through the beta).
    if len(got) < ant_sec.STATUS_LEN_V1_26:
        print(f"  FAIL: status reply is {len(got)} bytes, want "
              f"{ant_sec.STATUS_LEN}: {got.hex()}")
        return ["radiant security: status reply misframed"]

    try:
        st = ant_sec.decode_status(got)
    except ValueError as e:
        print(f"  FAIL: status reply did not decode ({e}): {got.hex()}")
        return ["radiant security: status reply misframed"]
    print(f"  OK: channel {st.channel} v{st.version} "
          f"switches={ant_sec.switches_str(st.switches)} "
          f"W={st.w} pages=0x{st.page_lo:02X}..0x{st.page_hi:02X} "
          f"epoch={st.epoch} verdict={ant_sec.verdict_str(st.verdict)} "
          f"enrolments={st.enrolments}"
          + ("" if st.dropped_direction is None
             else f" dropped_direction={st.dropped_direction}")
          + ("" if st.state_flags is None
             else " state=" + ("armed" if st.armed else
                               "pending" if st.pending else "unkeyed")))

    problems = []

    # A key needs a channel ID first: the provisioning device number is bound
    # into the KDF and read from the channel, not the wire. Without one,
    # CHANNEL_IN_WRONG_STATE is the honest reply, not a fault.
    code = command(dev, reader, ant_sec.MESG_SET_KEY,
                   ant_sec.encode_set_key(ch, bytes(range(16))))
    if code == RESPONSE_NO_ERROR:
        print("  OK: 128-bit root key accepted")
    else:
        print(f"  -- key refused, code {code} (a channel ID must be set first: "
              "the provisioning device number is bound into the KDF)")

    # A key that is not 128 bits must be refused. This is the one write whose
    # rejection is the interesting outcome.
    code = command(dev, reader, ant_sec.MESG_SET_KEY,
                   bytes([ch, 192]) + bytes(16))
    if code in (INVALID_MESSAGE, INVALID_PARAMETER_PROVIDED,
                CHANNEL_IN_WRONG_STATE):
        print(f"  OK: a 192-bit key is refused, code {code}")
    else:
        print(f"  FAIL: a 192-bit key answered {code}")
        problems.append("radiant security: an unsupported key length was accepted")

    # Descriptor encryption is refused in v1: the descriptor has no counter and
    # therefore no nonce. Underspecified rather than merely unbuilt, which is
    # why it must not quietly succeed.
    code = command(dev, reader, ant_sec.MESG_CONFIG,
                   bytes([ch, ant_sec.SW_CONF | ant_sec.SW_DESC_CONF, 2,
                          0x01, 0x0F]))
    if code == RESPONSE_NO_ERROR:
        print("  FAIL: descriptor encryption was accepted; it has no nonce source")
        problems.append("radiant security: descriptor encryption accepted")
    else:
        print(f"  OK: descriptor encryption refused, code {code}")

    # An illegal W must be refused: W has to divide 256 and 65536 or the spread
    # MAC stops resynchronising after a lost packet.
    code = command(dev, reader, ant_sec.MESG_CONFIG,
                   bytes([ch, ant_sec.SW_AUTH, 3, 0x01, 0x0F]))
    if code == RESPONSE_NO_ERROR:
        print("  FAIL: W=3 was accepted")
        problems.append("radiant security: an illegal MAC window was accepted")
    else:
        print(f"  OK: W=3 refused, code {code}")

    # Page 0x00 is the descriptor. Securing it would make the node's own
    # descriptor unreadable and the node undiscoverable, from one host typo.
    code = command(dev, reader, ant_sec.MESG_CONFIG,
                   bytes([ch, ant_sec.SW_AUTH, 2, 0x00, 0x0F]))
    if code == RESPONSE_NO_ERROR:
        print("  FAIL: a page range starting at the descriptor was accepted")
        problems.append("radiant security: page range low bound not enforced")
    else:
        print(f"  OK: a page range including the descriptor is refused, code {code}")

    # There is no read arm for a key anywhere, and a request for one must be
    # answered as though the device had never heard of the message.
    got = request(dev, reader, ch, ant_sec.MESG_SET_KEY)
    if isinstance(got, (int, type(None))):
        print(f"  OK: a key read is refused, code {got}")
    else:
        print(f"  FAIL: 0xF2 answered a read with {got.hex()}")
        problems.append("radiant security: a root key was readable")

    # Leave the channel as it was found: no switches, default range.
    command(dev, reader, ant_sec.MESG_CONFIG,
            ant_sec.encode_config(ch, 0, 2, 0x01, 0x0F))
    print("  OK: channel 0 left with no transforms on")
    return problems


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", help="match a device whose serial ends with this")
    parser.add_argument("--port", help="talk to a UART build over this serial port")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--radiant-security", action="store_true",
                        help="also probe the RadiANT security messages "
                             "(0xF1-0xF4). Off by default: a stock ANT stick "
                             "answers INVALID_MESSAGE to all four")
    parser.add_argument("--scan-mode", action="store_true",
                        help="also check Open Rx Scan Mode (0x5B) keeps "
                             "channel 0's RF and that lib config 0x80 "
                             "replaces 0xE0 on the air, and that 0x5B keeps "
                             "a keyed channel 0's key and policy (skipped "
                             "without RadiANT security). Puts a receiver on "
                             "the air; wants an ANT+ sensor in range")
    parser.add_argument("--scan-seconds", type=float, default=15.0)
    parser.add_argument("--burst-filter", action="store_true",
                        help="also check that filtered TRANSFER_TX_COMPLETED/"
                             "FAILED still free the bridge's burst buffer. "
                             "Opens a master (RF 70, network 0) and "
                             "transmits for a few seconds")
    parser.add_argument("-q", "--quiet", action="store_true")
    args = parser.parse_args()

    dev = open_device(not args.quiet, serial=args.serial, port=args.port,
                      baud=args.baud)
    reader = FrameReader(dev)

    print("\n[1/7] reset and capabilities")
    if not reset_stack(dev, reader):
        print("  FAIL: no startup message after reset")
        close_device(dev)
        return 1
    caps = request(dev, reader, 0, MESG_CAPABILITIES_ID)
    if not capabilities_usable(caps):
        print(f"  FAIL: capabilities unreadable ({caps})")
        close_device(dev)
        return 1
    if len(caps) < FULL_CAPABILITIES_LEN:
        # Said out loud so a short reply is visible in the log rather than
        # accepted silently; nothing below indexes past caps[6].
        extended = len(caps) - MIN_CAPABILITIES_LEN
        which = "absent" if extended == 0 else f"{extended} of 2"
        print(f"  OK: {caps.hex()} (standard 7 bytes; extended bytes {which})")
    else:
        print(f"  OK: {caps.hex()}")

    by_message = load_host_api()

    problems = []
    problems += check_coverage(dev, reader, caps[6], by_message)
    problems += check_adv_burst(dev, reader)
    problems += check_sdu(dev, reader)
    problems += check_event_filter(dev, reader)
    problems += check_lib_config(dev, reader)
    problems += check_encryption(dev, reader)
    if args.scan_mode:
        problems += check_scan_mode(dev, reader, args.scan_seconds)
        problems += check_scan_mode_keyed(dev, reader)
        problems += check_scan_mode_no_id(dev, reader)
    if args.burst_filter:
        problems += check_burst_filter(dev, reader)
    if args.radiant_security:
        problems += check_radiant_security(dev, reader)

    close_device(dev)

    print()
    if problems:
        print("FAILED:")
        for problem in problems:
            print(f"  - {problem}")
        return 1
    print("PASS: advertised features are bridged, and every set/get round-trips")
    return 0


if __name__ == "__main__":
    sys.exit(main())
