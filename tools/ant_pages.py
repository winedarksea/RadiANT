#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Encode and decode the ANT+ data pages this project cares about.

Pure functions over 8-byte payloads: no USB, no serial port, no hardware, so a
byte-order mistake is a unittest away (tools/test_ant_pages.py) instead of a
flash cycle. The constants mirror zephyr_aerosense/src/ant/ant_pages.h.

Four traps, because all four produce plausible-looking garbage rather than
an error:

- The combined speed-and-cadence page (device type 0x79) has **no page-number
  byte** - byte 0 is the low half of the cadence event time, so dispatching on
  payload[0] decodes it as whatever page that byte happens to name.
- Page 0x20 is big-endian; every other page here is little-endian.
- On heart rate (device type 0x78) **byte 0's high bit is the page-change
  toggle, not part of the page number** - pages there are 7-bit, which is also
  why the RadiANT compat pages below are all <= 0x7F.
- **Page numbers 0x10, 0x11 and 0x12 mean three different things on three
  different device types.** On bicycle power they are Standard Power, Wheel
  Torque and Crank Torque; on FE-C they are General FE Data, General Settings
  and Metabolic; 0x10 on SDM is the Distance and Strides Summary. Nothing in
  any of those payloads says which, so decode() dispatches on the device type
  first and each family keeps its own decoder table.
"""

from __future__ import annotations

import dataclasses
import math

# Network. 0x39 is 2457 MHz, the ANT+ public frequency; ant_scan.py spells the
# same number 57 because the message takes it as an offset from 2400 MHz.
ANT_PLUS_RF_FREQ = 0x39
ANT_PLUS_NETWORK_NUM = 0

# Bicycle Power, device type 0x0B, 8182 counts of 32768 Hz (~4.0049 Hz).
BPWR_DEVICE_TYPE = 0x0B
BPWR_PERIOD = 8182
PAGE_POWER_STANDARD = 0x10
PAGE_POWER_WHEEL_TORQUE = 0x11
PAGE_POWER_CRANK_TORQUE = 0x12
PAGE_POWER_TORQUE_FREQ = 0x20

# Bike speed and cadence. The combined sensor carries both halves in one page
# and is the only one of the three that reports cadence and speed together.
BSC_SPEED_DEVICE_TYPE = 0x7B
BSC_CADENCE_DEVICE_TYPE = 0x7A
BSC_COMBINED_DEVICE_TYPE = 0x79
BSC_SPEED_PERIOD = 0x1FB6      # 8118, ~4.04 Hz
BSC_CADENCE_PERIOD = 0x1FA6    # 8102, ~4.04 Hz
BSC_COMBINED_PERIOD = 0x1F96   # 8086, ~4.05 Hz

# Common pages. The profiles require both at least once per 65 messages, so a
# receiver that pairs on manufacturer id has something to pair on.
PAGE_COMMON_MANUFACTURER = 0x50   # page 80
PAGE_COMMON_PRODUCT = 0x51        # page 81
PAGE_COMMON_BATTERY = 0x52        # page 82
PAGE_COMMON_SUBFIELD = 0x54       # page 84; encoder is bench-only (ant_sim --page84)
# Data pages between common-page pairs: 120, not 64, because 64 is not what
# a real sensor does: sdk-ant's certified bicycle power profile interleaves
# page 80 at 119 and page 81 at 120, commented "Minimum: Interleave every 121
# messages".
COMMON_PAGE_INTERVAL = 120

# Marker for "this field is not being reported". The profiles spell it 0xFF in
# a byte and 0xFFFF in a word, and a receiver that treats it as a number reads
# 255 rpm or 65535 W.
INVALID_U8 = 0xFF
INVALID_U16 = 0xFFFF
INVALID_U32 = 0xFFFFFFFF

# Accumulators are 8 or 16 bits wide and are *meant* to wrap. A receiver
# subtracts in the same width and gets the right delta; one that promotes to
# int first gets a large negative number exactly once per wrap.
U8_WRAP = 1 << 8
U16_WRAP = 1 << 16
U32_WRAP = 1 << 32


def _u8(value: int) -> int:
    return value & 0xFF


def _u16(value: int) -> int:
    return value & 0xFFFF


def _le16(value: int) -> bytes:
    return bytes([value & 0xFF, (value >> 8) & 0xFF])


def _be16(value: int) -> bytes:
    return bytes([(value >> 8) & 0xFF, value & 0xFF])


def _rd_le16(payload: bytes, offset: int) -> int:
    return payload[offset] | (payload[offset + 1] << 8)


def _rd_be16(payload: bytes, offset: int) -> int:
    return (payload[offset] << 8) | payload[offset + 1]


def delta_u8(now: int, before: int) -> int:
    """Difference between two 8-bit accumulator readings, across the wrap."""
    return (now - before) % U8_WRAP


def delta_u16(now: int, before: int) -> int:
    """Difference between two 16-bit accumulator readings, across the wrap."""
    return (now - before) % U16_WRAP


# ---------------------------------------------------------------------------
# Bicycle power
# ---------------------------------------------------------------------------


def encode_power_std(event_count: int, cadence: int | None, acc_power: int,
                     inst_power: int, pedal_power: int | None = None) -> bytes:
    """Page 0x10, Standard Power Only.

        [0]    page 0x10
        [1]    update event count, +1 per power event, wraps at 256
        [2]    pedal power balance, 0xFF when not reported
        [3]    instantaneous cadence in rpm, 0xFF when not reported
        [4..5] accumulated power in watts (LE), wraps at 65536
        [6..7] instantaneous power in watts (LE)

    `cadence` and `pedal_power` accept None for "not reported" so callers do
    not have to remember which sentinel this page uses.
    """
    return bytes([
        PAGE_POWER_STANDARD,
        _u8(event_count),
        INVALID_U8 if pedal_power is None else _u8(pedal_power),
        INVALID_U8 if cadence is None else _u8(cadence),
    ]) + _le16(acc_power) + _le16(inst_power)


def decode_power_std(payload: bytes) -> dict:
    return {
        "page": payload[0],
        "event_count": payload[1],
        "pedal_power": None if payload[2] == INVALID_U8 else payload[2],
        "cadence": None if payload[3] == INVALID_U8 else payload[3],
        "acc_power": _rd_le16(payload, 4),
        "inst_power": _rd_le16(payload, 6),
    }


def encode_power_torque(page: int, event_count: int, ticks: int,
                        cadence: int | None, acc_period: int,
                        acc_torque: int) -> bytes:
    """Pages 0x11 (wheel torque) and 0x12 (crank torque).

        [0]    page 0x11 or 0x12
        [1]    update event count, +1 per wheel/crank revolution
        [2]    wheel or crank tick count, wraps at 256
        [3]    instantaneous cadence in rpm, 0xFF when not reported
        [4..5] accumulated period in 1/2048 s (LE), wraps at 65536
        [6..7] accumulated torque in 1/32 Nm (LE), wraps at 65536

    All four accumulators wrap independently - see the module note on wrap
    semantics.
    """
    if page not in (PAGE_POWER_WHEEL_TORQUE, PAGE_POWER_CRANK_TORQUE):
        raise ValueError(f"page 0x{page:02X} is not a torque page")

    return bytes([
        page,
        _u8(event_count),
        _u8(ticks),
        INVALID_U8 if cadence is None else _u8(cadence),
    ]) + _le16(acc_period) + _le16(acc_torque)


def decode_power_torque(payload: bytes) -> dict:
    return {
        "page": payload[0],
        "event_count": payload[1],
        "ticks": payload[2],
        "cadence": None if payload[3] == INVALID_U8 else payload[3],
        "acc_period": _rd_le16(payload, 4),
        "acc_torque": _rd_le16(payload, 6),
    }


def encode_power_torque_freq(event_count: int, slope_tenth_nm_hz: int,
                             time_stamp: int, torque_ticks: int) -> bytes:
    """Page 0x20, Crank Torque Frequency. Big-endian, unlike every other page.

        [0]    page 0x20
        [1]    update event count
        [2..3] slope in 1/10 Nm/Hz (BE)
        [4..5] time stamp in 1/2000 s (BE), wraps at 65536
        [6..7] torque ticks stamp (BE), wraps at 65536

    Some power meters emit only this page. aerosense ignores it today, which is
    write-back item 7; encoding it here is what makes that testable.
    """
    return (bytes([PAGE_POWER_TORQUE_FREQ, _u8(event_count)])
            + _be16(slope_tenth_nm_hz) + _be16(time_stamp)
            + _be16(torque_ticks))


def decode_power_torque_freq(payload: bytes) -> dict:
    return {
        "page": payload[0],
        "event_count": payload[1],
        "slope_tenth_nm_hz": _rd_be16(payload, 2),
        "time_stamp": _rd_be16(payload, 4),
        "torque_ticks": _rd_be16(payload, 6),
    }


def power_from_torque(delta_torque: int, delta_period: int) -> float:
    """Average watts between two torque-page samples.

    ANT+ Bicycle Power device profile:
        avg_torque_Nm  = delta_torque / 32 / delta_event
        avg_omega_rads = 2*pi * delta_event * 2048 / delta_period
        power_w        = avg_torque_Nm * avg_omega_rads

    delta_event cancels: the event count is not needed for the power figure,
    only to tell "no new event" from "a new event with zero torque" - both
    show up as delta_period == 0 otherwise.
    """
    if delta_period == 0:
        raise ZeroDivisionError("no elapsed accumulated period")
    return delta_torque * (2.0 * math.pi * 64.0) / delta_period


def power_from_torque_freq(delta_event: int, delta_time: int,
                           delta_ticks: int, slope_tenth_nm_hz: int,
                           offset_hz: float = 0.0) -> float:
    """Average watts between two page-0x20 samples.

    Unlike the torque pages, delta_event does *not* cancel here: the torque
    comes from a tick frequency and the angular velocity from the event count,
    so both are needed.
    """
    if delta_time == 0:
        raise ZeroDivisionError("no elapsed time stamp")
    elapsed_s = delta_time / 2000.0
    torque_hz = delta_ticks / elapsed_s - offset_hz
    torque_nm = torque_hz / (slope_tenth_nm_hz / 10.0)
    omega = 2.0 * math.pi * delta_event / elapsed_s
    return torque_nm * omega


def torque_nm_for(watts: float, rpm: float) -> float:
    """Crank torque that produces `watts` at `rpm`. 100 W at 80 rpm is ~11.9 Nm."""
    if rpm <= 0.0:
        return 0.0
    return watts / (2.0 * math.pi * rpm / 60.0)


# ---------------------------------------------------------------------------
# Bike speed and cadence
# ---------------------------------------------------------------------------


def encode_bsc_combined(cad_event_time: int, cad_revs: int,
                       spd_event_time: int, spd_revs: int) -> bytes:
    """The combined speed-and-cadence page, device type 0x79.

        [0..1] cadence event time in 1/1024 s (LE), wraps at 65536
        [2..3] cumulative crank revolutions (LE), wraps at 65536
        [4..5] speed event time in 1/1024 s (LE), wraps at 65536
        [6..7] cumulative wheel revolutions (LE), wraps at 65536

    No page number (see the module docstring's first trap). That is also why
    the cadence half is so easy to lose: bytes [4..7] alone are a valid-looking
    speed-only page, and reading only those is exactly what aerosense does
    today (write-back item 2).
    """
    return (_le16(cad_event_time) + _le16(cad_revs)
            + _le16(spd_event_time) + _le16(spd_revs))


def decode_bsc_combined(payload: bytes) -> dict:
    return {
        "cad_event_time": _rd_le16(payload, 0),
        "cad_revs": _rd_le16(payload, 2),
        "spd_event_time": _rd_le16(payload, 4),
        "spd_revs": _rd_le16(payload, 6),
    }


def cadence_rpm_from(delta_revs: int, delta_event_time: int) -> float:
    """Crank rpm between two combined-page samples. Event time is 1/1024 s."""
    if delta_event_time == 0:
        raise ZeroDivisionError("no elapsed event time")
    return delta_revs * 1024.0 * 60.0 / delta_event_time


def speed_mps_from(delta_revs: int, delta_event_time: int,
                   wheel_circ_m: float = 2.105) -> float:
    """Metres per second between two combined-page samples."""
    if delta_event_time == 0:
        raise ZeroDivisionError("no elapsed event time")
    return delta_revs * wheel_circ_m * 1024.0 / delta_event_time


# ---------------------------------------------------------------------------
# Bike speed (device type 0x7B) and bike cadence (0x7A), standalone pages
#
# The two device types share one layout. Bytes [4..7] are the event time and
# cumulative revolutions on every page. Byte 0 is the 7-bit page number plus a
# toggle in bit 7 that flips every 4 messages. Pages 1-3 are background pages,
# which a transmitter sends every 65th message.
# ---------------------------------------------------------------------------


def _bsc_byte0(page: int, toggle: int) -> int:
    return ((toggle & 1) << 7) | page


def encode_bsc_page0(toggle: int, event_time: int, revs: int) -> bytes:
    """Default page 0. Bytes [1..3] are reserved and encode as 0xFF."""
    return (bytes([_bsc_byte0(0, toggle), 0xFF, 0xFF, 0xFF])
            + _le16(event_time) + _le16(revs))


def encode_bsc_page1(toggle: int, operating_s: int,
                     event_time: int, revs: int) -> bytes:
    """Background page 1: cumulative operating time, u24 in 2 s units."""
    return (bytes([_bsc_byte0(1, toggle)])
            + (operating_s // 2).to_bytes(3, "little")
            + _le16(event_time) + _le16(revs))


def encode_bsc_page2(toggle: int, manufacturer_id: int, serial_hi: int,
                     event_time: int, revs: int) -> bytes:
    """Background page 2: manufacturer ID and serial number upper 16 bits."""
    return (bytes([_bsc_byte0(2, toggle), manufacturer_id])
            + _le16(serial_hi) + _le16(event_time) + _le16(revs))


def encode_bsc_page3(toggle: int, hw_version: int, sw_version: int,
                     model_number: int, event_time: int, revs: int) -> bytes:
    """Background page 3: hardware, software and model numbers."""
    return (bytes([_bsc_byte0(3, toggle), hw_version, sw_version,
                   model_number])
            + _le16(event_time) + _le16(revs))


def decode_bsc_standalone(payload: bytes) -> dict:
    """A 0x7B or 0x7A page. Bytes 4..7 are the measurement on every frame,
    a legacy sensor's included, so they decode whatever byte 0 says. Only
    the page metadata is gated: pages 4 and up are unknown, not guessed at,
    and keep their raw bytes. A legacy frame's byte 0 is garbage, so its
    "page" means nothing; this stateless decoder can't apply the
    changed-once rule radiant_profile_bsc_page() applies."""
    page = payload[0] & 0x7F
    result = {
        "page": page,
        "event_time": _rd_le16(payload, 4),
        "revs": _rd_le16(payload, 6),
    }
    if page > 3:
        result["raw"] = payload
        return result
    result["toggle"] = payload[0] >> 7
    if page == 1:
        result["operating_s"] = int.from_bytes(payload[1:4], "little") * 2
    elif page == 2:
        result["manufacturer_id"] = payload[1]
        result["serial_hi"] = _rd_le16(payload, 2)
    elif page == 3:
        result["hw_version"] = payload[1]
        result["sw_version"] = payload[2]
        result["model_number"] = payload[3]
    return result


# ---------------------------------------------------------------------------
# Heart rate, device type 0x78
#
# * Byte 0's high bit is NOT part of the page number - it's the page-change
#   toggle, so page numbers here are 7-bit (0x00..0x7F) and the manufacturer-
#   private range other profiles use (0xF0..0xFF) is unreachable.
# * Bytes [4..7] (event time, beat count, computed HR) are the same on every
#   page; every encoder below takes them and none can opt out.
# ---------------------------------------------------------------------------

HRM_DEVICE_TYPE = 0x78

# The three permitted channel periods, in counts of 1/32768 s. A period must
# match exactly or the channel won't open, so this is a closed set, not a rate
# choice: 8070 (~4.06 Hz, default), 16140 (~2.03 Hz), 32280 (~1.02 Hz). Tier I's
# interval is in SECONDS, so a slower profile spends proportionally fewer of
# its slots on RadiANT attestation, not more.
HRM_PERIOD = 8070
HRM_PERIOD_HALF = 16140
HRM_PERIOD_QUARTER = 32280
HRM_PERIODS = (HRM_PERIOD, HRM_PERIOD_HALF, HRM_PERIOD_QUARTER)

# Bicycle power's permitted set, enumerated for the same reason and in the same
# shape. One rate, so a compat power node has no choice to get wrong - and the
# tuple exists so that "one" is a recorded fact rather than an omission.
BPWR_PERIODS = (BPWR_PERIOD,)

PAGE_HR_DEFAULT = 0x00
PAGE_HR_CUMULATIVE_TIME = 0x01
PAGE_HR_MANUFACTURER = 0x02
PAGE_HR_PRODUCT = 0x03
PAGE_HR_PREVIOUS_BEAT = 0x04
PAGE_HR_CAPABILITIES = 0x06
PAGE_HR_BATTERY = 0x07
PAGE_HR_DEVICE_INFO = 0x09

HR_PAGE_TOGGLE = 0x80
HR_PAGE_NUMBER_MASK = 0x7F

# Event times are 1/1024 s here, not the 1/2048 s of the power torque pages and
# not the 1/2000 s of page 0x20. Three profiles, three time bases.
HR_EVENT_TIME_HZ = 1024
# Cumulative operating time counts two-second units, so the 24-bit field covers
# about 388 days.
HR_OPERATING_TIME_UNIT_S = 2
# Computed heart rate spells "no reading" as 0, not as 0xFF. A receiver that
# reached for INVALID_U8 here would report a plausible 255 bpm.
HR_INVALID_BPM = 0


def _hr_page(page: int, body: bytes, event_time: int, beat_count: int,
             computed_hr: int | None, toggle: bool) -> bytes:
    """Byte 0 and the shared tail, around three page-specific bytes."""
    if not 0 <= page <= HR_PAGE_NUMBER_MASK:
        raise ValueError(f"heart-rate page 0x{page:02X} is not 7-bit; byte 0 "
                         "bit 7 is the page-change toggle")
    if len(body) != 3:
        raise ValueError(f"bytes [1..3] are 3 bytes, got {len(body)}")
    return (bytes([page | (HR_PAGE_TOGGLE if toggle else 0)]) + bytes(body)
            + _le16(event_time)
            + bytes([_u8(beat_count),
                     HR_INVALID_BPM if computed_hr is None
                     else _u8(computed_hr)]))


def decode_hr_common(payload: bytes) -> dict:
    """The four bytes every heart-rate page carries, plus byte 0's two halves."""
    return {
        "page": payload[0] & HR_PAGE_NUMBER_MASK,
        "toggle": bool(payload[0] & HR_PAGE_TOGGLE),
        "event_time": _rd_le16(payload, 4),
        "beat_count": payload[6],
        "computed_hr": (None if payload[7] == HR_INVALID_BPM else payload[7]),
    }


def encode_hr_default(event_time: int, beat_count: int,
                      computed_hr: int | None, toggle: bool = False) -> bytes:
    """Page 0x00, the default page - the one a strap must always be able to send.

        [0]    bits 6:0 page 0x00, bit 7 page-change toggle
        [1..3] reserved, 0xFF
        [4..5] heartbeat event time (LE), 1/1024 s, wraps at 65536
        [6]    heartbeat count, wraps at 256
        [7]    computed heart rate in bpm, 0 = no reading
    """
    return _hr_page(PAGE_HR_DEFAULT, bytes([INVALID_U8] * 3), event_time,
                    beat_count, computed_hr, toggle)


def decode_hr_default(payload: bytes) -> dict:
    return decode_hr_common(payload)


def encode_hr_cumulative_time(operating_time: int, event_time: int,
                              beat_count: int, computed_hr: int | None,
                              toggle: bool = False) -> bytes:
    """Page 0x01, cumulative operating time. A background page.

        [1..3] cumulative operating time (LE u24), 2-second units
    """
    return _hr_page(PAGE_HR_CUMULATIVE_TIME,
                    (operating_time & 0xFFFFFF).to_bytes(3, "little"),
                    event_time, beat_count, computed_hr, toggle)


def decode_hr_cumulative_time(payload: bytes) -> dict:
    result = decode_hr_common(payload)
    result["operating_time"] = int.from_bytes(payload[1:4], "little")
    result["operating_time_s"] = (result["operating_time"]
                                  * HR_OPERATING_TIME_UNIT_S)
    return result


def encode_hr_manufacturer(manufacturer_id: int, serial_upper16: int,
                           event_time: int, beat_count: int,
                           computed_hr: int | None,
                           toggle: bool = False) -> bytes:
    """Page 0x02, manufacturer information. A background page.

        [1]    manufacturer id, 8 bits here rather than the 16 of common page 80
        [2..3] serial number, UPPER 16 bits (LE on the wire)

    Per the primary spec's section 5.3.4.3: the ANT device number supplies the
    LOWER 16 bits of the 32-bit serial. `serial_number = (serial_upper16 << 16)
    | device_number`, not the other way round - the field here is called
    "Serial Number LSB/MSB" in the spec's own byte table because its own two
    bytes are little-endian, which is a different axis from which HALF of the
    32-bit serial this field is.
    """
    return _hr_page(PAGE_HR_MANUFACTURER,
                    bytes([_u8(manufacturer_id)]) + _le16(serial_upper16),
                    event_time, beat_count, computed_hr, toggle)


def decode_hr_manufacturer(payload: bytes) -> dict:
    result = decode_hr_common(payload)
    result["manufacturer_id"] = payload[1]
    result["serial_upper16"] = _rd_le16(payload, 2)
    return result


def encode_hr_product(hw_version: int, sw_version: int, model_number: int,
                      event_time: int, beat_count: int,
                      computed_hr: int | None, toggle: bool = False) -> bytes:
    """Page 0x03, product information. A background page.

        [1] hardware version
        [2] software version
        [3] model number
    """
    return _hr_page(PAGE_HR_PRODUCT,
                    bytes([_u8(hw_version), _u8(sw_version),
                           _u8(model_number)]),
                    event_time, beat_count, computed_hr, toggle)


def decode_hr_product(payload: bytes) -> dict:
    result = decode_hr_common(payload)
    result["hw_version"] = payload[1]
    result["sw_version"] = payload[2]
    result["model_number"] = payload[3]
    return result


def encode_hr_previous_beat(previous_event_time: int, event_time: int,
                            beat_count: int, computed_hr: int | None,
                            manufacturer_specific: int | None = None,
                            toggle: bool = False) -> bytes:
    """Page 0x04, previous heartbeat time. A main page, not a background one.

        [1]    manufacturer-specific, 0xFF when unused
        [2..3] previous heartbeat event time (LE), 1/1024 s

    Two consecutive event times on one page let a receiver compute an R-R
    interval from a single packet instead of differencing two.
    """
    return _hr_page(PAGE_HR_PREVIOUS_BEAT,
                    bytes([INVALID_U8 if manufacturer_specific is None
                           else _u8(manufacturer_specific)])
                    + _le16(previous_event_time),
                    event_time, beat_count, computed_hr, toggle)


def decode_hr_previous_beat(payload: bytes) -> dict:
    result = decode_hr_common(payload)
    result["manufacturer_specific"] = (None if payload[1] == INVALID_U8
                                       else payload[1])
    result["previous_event_time"] = _rd_le16(payload, 2)
    result["rr_interval_ms"] = (
        delta_u16(result["event_time"], result["previous_event_time"])
        * 1000.0 / HR_EVENT_TIME_HZ)
    return result


def encode_hr_capabilities(event_time: int, beat_count: int,
                           computed_hr: int | None, supported: int = 0,
                           enabled: int = 0, toggle: bool = False) -> bytes:
    """Page 0x06, capabilities. A background page.

        [1] reserved, 0xFF
        [2] features supported: bit 0 running, 1 cycling, 2 swimming, 3 gym mode
        [3] features enabled, the same bits
    """
    return _hr_page(PAGE_HR_CAPABILITIES,
                    bytes([INVALID_U8, _u8(supported), _u8(enabled)]),
                    event_time, beat_count, computed_hr, toggle)


def decode_hr_capabilities(payload: bytes) -> dict:
    result = decode_hr_common(payload)
    result["features_supported"] = payload[2]
    result["features_enabled"] = payload[3]
    return result


def encode_hr_battery(level_percent: int | None, event_time: int,
                      beat_count: int, computed_hr: int | None,
                      volts: float | None = None, status: int = 7,
                      toggle: bool = False) -> bytes:
    """Page 0x07, battery status. Sent once something about it is known.

        [1] battery level in percent, 0xFF = not used
        [2] fractional voltage, 1/256 V
        [3] bits 3:0 whole volts (15 = invalid), 6:4 status, 7 reserved
    """
    fraction, coarse = INVALID_U8, 0x0F
    if volts is not None:
        coarse, fraction = divmod(int(round(volts * 256)), 256)
        if not 0 <= coarse <= 14:
            raise ValueError(f"{volts} V does not fit 0..14 V")
    if level_percent is not None and not 0 <= level_percent <= 100:
        raise ValueError(f"battery level {level_percent} % is not 0..100")
    return _hr_page(PAGE_HR_BATTERY,
                    bytes([INVALID_U8 if level_percent is None
                           else level_percent, fraction,
                           coarse | (status & 7) << 4]),
                    event_time, beat_count, computed_hr, toggle)


def decode_hr_battery(payload: bytes) -> dict:
    result = decode_hr_common(payload)
    coarse = payload[3] & 0x0F
    result["battery_level"] = payload[1] if payload[1] <= 100 else None
    result["battery_volts"] = (None if coarse == 0x0F
                               else coarse + payload[2] / 256)
    result["battery_status"] = payload[3] >> 4 & 7
    return result


def encode_hr_device_info(computed: bool, event_time: int, beat_count: int,
                          computed_hr: int | None,
                          toggle: bool = False) -> bytes:
    """Page 0x09, device information. Sent on request.

        [1]    bits 1:0 beat times: 0 measured, 1 computed; the rest set
        [2..3] reserved, 0xFF
    """
    return _hr_page(PAGE_HR_DEVICE_INFO,
                    bytes([0xFC | int(computed), INVALID_U8, INVALID_U8]),
                    event_time, beat_count, computed_hr, toggle)


def decode_hr_device_info(payload: bytes) -> dict:
    result = decode_hr_common(payload)
    result["beat_time_type"] = payload[1] & 3
    return result


def heart_rate_bpm_from(delta_beats: int, delta_event_time: int) -> float:
    """Beats per minute between two heart-rate samples.

    The computed-heart-rate byte is the sensor's own answer and is a
    convenience; this is the accumulator pair, which is what survives a lost
    packet.
    """
    if delta_event_time == 0:
        raise ZeroDivisionError("no elapsed event time")
    return delta_beats * HR_EVENT_TIME_HZ * 60.0 / delta_event_time


_HR_DECODERS = {
    PAGE_HR_DEFAULT: decode_hr_default,
    PAGE_HR_CUMULATIVE_TIME: decode_hr_cumulative_time,
    PAGE_HR_MANUFACTURER: decode_hr_manufacturer,
    PAGE_HR_PRODUCT: decode_hr_product,
    PAGE_HR_PREVIOUS_BEAT: decode_hr_previous_beat,
    PAGE_HR_CAPABILITIES: decode_hr_capabilities,
    PAGE_HR_BATTERY: decode_hr_battery,
    PAGE_HR_DEVICE_INFO: decode_hr_device_info,
}


# ---------------------------------------------------------------------------
# Running dynamics, device type 0x1E
#
#   * Byte 0 is the WHOLE 8-bit page number - no page-change toggle, nothing
#     masks it.
#   * No two pages share a tail: page 0x00 and 0x01 have no field in common.
#   * Every metric is split fixed-point with four different fraction widths
#     (cadence 1/32, vert. osc. 1/4 mm, stance 1/4 %, balance/vert. ratio
#     1/32 %); encoders take values already in wire scale.
#
# Three easy-to-misread splits:
#   * Ground contact time: 3 low bits in byte [4] bits 5..7, 8 high bits in
#     byte [5] - reversed from every other split field here.
#   * Stance time's 2-bit fraction and balance's 5-bit fraction both split
#     across a byte boundary LOW BIT FIRST - reversed reads wrong by 2x, but
#     only when the low bit is set.
#   * Page 0x01's two reserved bits are 0b11; page 0x00's one reserved bit is
#     0. Both intentional.
# ---------------------------------------------------------------------------

RD_DEVICE_TYPE = 0x1E

# The two channel periods. 4096 (8 Hz) is a standalone RD pod; 8070 (~4.06 Hz)
# is the RD channel an HR-RD strap opens beside its heart-rate channel, and it
# matches the heart-rate rate because it was opened from that channel.
RD_PERIOD = 4096
RD_PERIOD_HR_RD = 8070
RD_PERIODS = (RD_PERIOD, RD_PERIOD_HR_RD)

# Transmission types. The low nibble is fixed by the profile; the high nibble
# is the optional 20-bit device-number extension, so these are what a sensor
# that does not extend its device number transmits.
RD_TRANS_TYPE = 0x05
RD_TRANS_TYPE_HR_RD = 0x01

# A standalone pod lives on the ANT+ public frequency; an HR-RD strap's RD
# channel is told which of four to use. THE ENUMERATION IS NOT SORTED - code 3
# is 2475 MHz and code 4 is 2461 MHz - and that is transcribed from the two
# places the document states it, which agree with each other.
RD_RF_FREQ = 57
RD_RF_ENUM = {0: None, 1: 3, 2: 39, 3: 75, 4: 61}
RD_RF_FREQS = (3, 39, 61, 75)

PAGE_RD_A = 0x00
PAGE_RD_B = 0x01
PAGE_RD_SPEED = 0x10
PAGE_RD_LEADER_REQUEST = 0x20
PAGE_RD_OPEN_CHANNEL = 0x4A
# Page 75, Close Session: listed in table 6-6 with NO byte layout. A sensor
# acts on byte [0] alone (radiant_profile_rd_session.c).
PAGE_RD_CLOSE_SESSION = 0x4B

# Common page 88, Sensor Location (table 6-15): FIT body_location in byte [7].
PAGE_COMMON_SENSOR_LOCATION = 0x58

# Session timers in ms (section 4.4), as radiant_profile_rd.h names them.
RD_LEADER_TIMEOUT_DEFAULT_MS = 10000   # standalone pod; must exceed 5000
RD_LEADER_TIMEOUT_MIN_MS = 5000        # exclusive
RD_SESSION_FIRST_PING_MS = 30000       # HR-RD strap: first ping after opening
RD_SESSION_PING_MS = 10000             # HR-RD strap: between pings
RD_PING_INTERVAL_MS = 1000             # HR-RD display: 1 Hz pings
RD_OPEN_WAIT_MS = 5000                 # HR-RD display: ack'd 0x4A, no enum yet
RD_OPEN_ROUND_MS = 30000               # HR-RD display: pause between rounds of tries
RD_OPEN_CMD_TRIES = 3
RD_REQUEST_4A_TRIES = 3
RD_LEADER_REQ_TRIES = 3

# What an RD master serves on page 70: 80, 81, plus 82 / 88 when configured.
RD_REQUESTABLE = (0x50, 0x51, 0x52, PAGE_COMMON_SENSOR_LOCATION)

# Every measurement on this profile spells "invalid / no motion detected" as
# ZERO, not as INVALID_U8. A decoder reaching for the common sentinel reads a
# stationary runner as a real measurement on every field.
RD_INVALID = 0

# 101..127 is reserved on every percentage field, so a sensor clamping a
# computed percentage clamps to 100 and not to the field maximum.
RD_PERCENT_RESERVED_MIN = 101

RD_LEADER_NONE = 0x0000
RD_LEADER_HR_RD = 0xFFFF

# Page 0x10's two sentinels are different values in different widths, and
# either one alone invalidates the speed.
RD_SPEED_INVALID_INT = 0x0F
RD_SPEED_INVALID_FRAC = 0xFF

# The wire scales, one per fractional field.
RD_CADENCE_PER_STRIDE_MIN = 32
RD_VERT_OSC_PER_MM = 4
RD_STANCE_PER_PERCENT = 4
RD_BALANCE_PER_PERCENT = 32
RD_VERT_RATIO_PER_PERCENT = 32
RD_SPEED_PER_MPS = 256


def _rd_check(name: str, value: int, maximum: int) -> int:
    if not 0 <= value <= maximum:
        raise ValueError(f"{name} is {value}, outside 0..{maximum} in its "
                         "wire scale")
    return value


def _rd_check_percent(name: str, scaled: int, per_percent: int,
                      maximum: int) -> int:
    _rd_check(name, scaled, maximum)
    if scaled // per_percent >= RD_PERCENT_RESERVED_MIN:
        raise ValueError(f"{name} is {scaled / per_percent}%, and 101..127 is "
                         "reserved on every percentage field of this profile")
    return scaled


def encode_rd_a(cadence_32: int, vert_osc_quarter_mm: int, gct_ms: int,
                stance_quarter: int, step_count: int, walking: bool = False,
                bidirectional: bool = False) -> bytes:
    """Page 0x00, Running Dynamics A.

    Every argument is in its wire scale: cadence in 1/32 strides/min, vertical
    oscillation in 1/4 mm, ground contact time in whole ms, stance time in
    1/4 %. `step_count` is a 7-bit rollover accumulator and is meant to wrap.
    """
    _rd_check("cadence_32", cadence_32, 8191)
    _rd_check("vert_osc_quarter_mm", vert_osc_quarter_mm, 8191)
    _rd_check("gct_ms", gct_ms, 2047)
    _rd_check_percent("stance_quarter", stance_quarter,
                      RD_STANCE_PER_PERCENT, 511)
    _rd_check("step_count", step_count, 127)

    vo_mm, vo_frac = divmod(vert_osc_quarter_mm, RD_VERT_OSC_PER_MM)
    stance_int, stance_frac = divmod(stance_quarter, RD_STANCE_PER_PERCENT)
    cadence_int, cadence_frac = divmod(cadence_32, RD_CADENCE_PER_STRIDE_MIN)
    return bytes([
        PAGE_RD_A,
        cadence_int,
        cadence_frac | (0x20 if walking else 0) | (0x40 if bidirectional else 0),
        vo_mm & 0xFF,
        ((vo_mm >> 8) & 0x07) | (vo_frac << 3) | ((gct_ms & 0x07) << 5),
        (gct_ms >> 3) & 0xFF,
        stance_int | ((stance_frac & 0x01) << 7),
        ((stance_frac >> 1) & 0x01) | ((step_count & 0x7F) << 1),
    ])


def decode_rd_a(payload: bytes) -> dict:
    vo_mm = payload[3] | ((payload[4] & 0x07) << 8)
    stance_int = payload[6] & 0x7F
    stance_frac = ((payload[6] >> 7) & 0x01) | ((payload[7] & 0x01) << 1)
    return {
        "page": payload[0],
        "cadence_32": (payload[1] * RD_CADENCE_PER_STRIDE_MIN
                       + (payload[2] & 0x1F)) if payload[1] else RD_INVALID,
        "walking": bool(payload[2] & 0x20),
        "bidirectional": bool(payload[2] & 0x40),
        "vert_osc_quarter_mm": (vo_mm * RD_VERT_OSC_PER_MM
                                + ((payload[4] >> 3) & 0x03)) if vo_mm
                               else RD_INVALID,
        "gct_ms": ((payload[4] >> 5) & 0x07) | (payload[5] << 3),
        "stance_quarter": (stance_int * RD_STANCE_PER_PERCENT + stance_frac)
                          if stance_int else RD_INVALID,
        "step_count": (payload[7] >> 1) & 0x7F,
    }


def encode_rd_b(balance_32: int, vert_ratio_32: int, step_length_mm: int,
                session_leader: int = RD_LEADER_NONE,
                upside_down: bool = False) -> bytes:
    """Page 0x01, Running Dynamics B.

    Balance and vertical ratio are in 1/32 %, step length in whole mm.
    `session_leader` is RD_LEADER_HR_RD on an HR-RD strap, whose leader is
    negotiated on the heart-rate channel with page 74 instead of in this field.
    """
    _rd_check_percent("balance_32", balance_32, RD_BALANCE_PER_PERCENT, 4095)
    _rd_check_percent("vert_ratio_32", vert_ratio_32,
                      RD_VERT_RATIO_PER_PERCENT, 4095)
    _rd_check("step_length_mm", step_length_mm, 8191)

    bal_int, bal_frac = divmod(balance_32, RD_BALANCE_PER_PERCENT)
    vr_int, vr_frac = divmod(vert_ratio_32, RD_VERT_RATIO_PER_PERCENT)
    return bytes([
        PAGE_RD_B,
        bal_int | ((bal_frac & 0x01) << 7),
        ((bal_frac >> 1) & 0x0F) | ((vr_int & 0x0F) << 4),
        ((vr_int >> 4) & 0x07) | (vr_frac << 3),
        step_length_mm & 0xFF,
        # Bits 6..7 reserved and set to 0b11 here, against page 0x00's single
        # reserved bit set to 0.
        ((step_length_mm >> 8) & 0x1F) | (0x20 if upside_down else 0) | 0xC0,
        session_leader & 0xFF,
        (session_leader >> 8) & 0xFF,
    ])


def decode_rd_b(payload: bytes) -> dict:
    bal_int = payload[1] & 0x7F
    bal_frac = ((payload[1] >> 7) & 0x01) | ((payload[2] & 0x0F) << 1)
    vr_int = ((payload[2] >> 4) & 0x0F) | ((payload[3] & 0x07) << 4)
    return {
        "page": payload[0],
        "balance_32": (bal_int * RD_BALANCE_PER_PERCENT + bal_frac)
                      if bal_int else RD_INVALID,
        "vert_ratio_32": vr_int * RD_VERT_RATIO_PER_PERCENT
                         + ((payload[3] >> 3) & 0x1F),
        "step_length_mm": payload[4] | ((payload[5] & 0x1F) << 8),
        "upside_down": bool(payload[5] & 0x20),
        "session_leader": _rd_le16(payload, 6),
    }


def encode_rd_speed(speed_256: int | None) -> bytes:
    """Page 0x10, from the session leader to the sensor on the back channel.

    `speed_256` is 1/256 m/s, or None for "no speed". 0x0F is the integer
    field's sentinel, so 15 m/s is not expressible and the range stops at
    14.996 m/s.
    """
    if speed_256 is None:
        whole, frac = RD_SPEED_INVALID_INT, RD_SPEED_INVALID_FRAC
    else:
        _rd_check("speed_256", speed_256, RD_SPEED_INVALID_INT * 256 - 1)
        whole, frac = divmod(speed_256, RD_SPEED_PER_MPS)
        # 0xFF is the fraction's own sentinel: 255/256 goes out as 254/256.
        if frac == RD_SPEED_INVALID_FRAC:
            frac -= 1
    return bytes([PAGE_RD_SPEED,
                  (whole & 0x0F) | ((frac & 0x0F) << 4),
                  ((frac >> 4) & 0x0F) | 0xF0]) + bytes([INVALID_U8] * 5)


def decode_rd_speed(payload: bytes) -> dict:
    whole = payload[1] & 0x0F
    frac = ((payload[1] >> 4) & 0x0F) | ((payload[2] & 0x0F) << 4)
    invalid = whole == RD_SPEED_INVALID_INT or frac == RD_SPEED_INVALID_FRAC
    return {
        "page": payload[0],
        "speed_256": None if invalid else whole * RD_SPEED_PER_MPS + frac,
    }


def encode_rd_leader_request(leader_id: int) -> bytes:
    """Page 0x20, sent by a display as an acknowledged message."""
    if not 1 <= leader_id <= 0xFFFF:
        raise ValueError("session leader id 0x0000 is the invalid value and a "
                         "manufacturer must verify it is never transmitted")
    return (bytes([PAGE_RD_LEADER_REQUEST]) + _le16(leader_id)
            + bytes([INVALID_U8] * 5))


def decode_rd_leader_request(payload: bytes) -> dict:
    return {"page": payload[0], "leader_id": _rd_le16(payload, 1)}


def encode_rd_open_channel(leader_id_24: int, rf_freq: int,
                           period: int = RD_PERIOD_HR_RD) -> bytes:
    """Page 0x4A, sent by a display on the HEART-RATE channel, not this one.

    `rf_freq` is the RF index itself (3, 39, 61 or 75), not the enumeration
    that heart-rate page 0x04 byte [1] carries.
    """
    if not 0 <= leader_id_24 <= 0xFFFFFF:
        raise ValueError("session leader id is the lower 3 bytes of a serial")
    if rf_freq not in RD_RF_FREQS:
        raise ValueError(f"RF index {rf_freq} is not one of {RD_RF_FREQS}")
    if period != RD_PERIOD_HR_RD:
        raise ValueError(f"the RD channel period is fixed at {RD_PERIOD_HR_RD}")
    return (bytes([PAGE_RD_OPEN_CHANNEL,
                   leader_id_24 & 0xFF,
                   (leader_id_24 >> 8) & 0xFF,
                   (leader_id_24 >> 16) & 0xFF,
                   RD_DEVICE_TYPE,
                   rf_freq])
            + _le16(period))


def decode_rd_open_channel(payload: bytes) -> dict:
    return {
        "page": payload[0],
        "leader_id_24": (payload[1] | (payload[2] << 8) | (payload[3] << 16)),
        "device_type": payload[4],
        "rf_freq": payload[5],
        "period": _rd_le16(payload, 6),
    }


def encode_rd_open_channel_reply(leader_id_24: int | None,
                                 rf_freq: int | None = None) -> bytes:
    """The page 0x4A a strap sends back on request (MD_HRR_002).

    With no session (leader None) the leader is reset to 0 and the frequency
    byte is 0xFF; radiant_profile_rd_session_open_cmd_body() builds the same.
    """
    if leader_id_24 is None:
        return (bytes([PAGE_RD_OPEN_CHANNEL, 0, 0, 0, RD_DEVICE_TYPE, INVALID_U8])
                + _le16(RD_PERIOD_HR_RD))
    return encode_rd_open_channel(leader_id_24, rf_freq)


def encode_common_88(location: int) -> bytes:
    """Common page 88, Sensor Location: bytes [1..6] reserved 0xFF."""
    if not 0 <= location <= 0xFF:
        raise ValueError("body_location is one byte")
    return bytes([PAGE_COMMON_SENSOR_LOCATION] + [INVALID_U8] * 6 + [location])


def decode_common_88(payload: bytes) -> dict:
    return {"page": PAGE_COMMON_SENSOR_LOCATION, "location": payload[7]}


def rd_rf_from_hr_page4(manufacturer_byte: int) -> int | None:
    """The RF index an HR-RD strap advertises in heart-rate page 0x04 byte [1].

    None for the "not open" code AND for every value outside the enumeration -
    two different facts a receiver must act on identically: on a strap without
    running dynamics that byte is manufacturer-specific and off-limits.
    """
    return RD_RF_ENUM.get(manufacturer_byte)


_RD_DECODERS = {
    PAGE_RD_A: decode_rd_a,
    PAGE_RD_B: decode_rd_b,
    PAGE_RD_SPEED: decode_rd_speed,
    PAGE_RD_LEADER_REQUEST: decode_rd_leader_request,
    PAGE_RD_OPEN_CHANNEL: decode_rd_open_channel,
    PAGE_RD_CLOSE_SESSION: lambda p: {"page": PAGE_RD_CLOSE_SESSION},
    PAGE_COMMON_SENSOR_LOCATION: decode_common_88,
}


# ---------------------------------------------------------------------------
# Tracker (Asset Tracker), device type 0x29
# One tracker reports MANY assets, each identified by a 5-bit asset index on
# pages 1, 2, 16 and 17 - not a device number, not reused when removed.
#
# Location splits across TWO pages: page 1 carries distance, bearing, status
# and latitude's LOW 16 bits; page 2 carries latitude's HIGH 16 bits and the
# whole 32-bit longitude. Page 1 alone is a quarter of a position, not half.
# ---------------------------------------------------------------------------

TRK_DEVICE_TYPE = 0x29
TRK_PERIOD = 2048          # 16 Hz, the profile's one permitted rate
TRK_PERIODS = (TRK_PERIOD,)
TRK_RF_FREQ = 57

PAGE_TRK_LOCATION_1 = 0x01
PAGE_TRK_LOCATION_2 = 0x02
PAGE_TRK_NO_ASSETS = 0x03
PAGE_TRK_IDENT_1 = 0x10
PAGE_TRK_IDENT_2 = 0x11
PAGE_TRK_DISCONNECT = 0x20

TRK_ASSET_INDEX_MASK = 0x1F
TRK_MAX_ASSETS = 32

TRK_STATUS_LOW_BATTERY = 1 << 3
TRK_STATUS_GPS_LOST = 1 << 4
TRK_STATUS_COMM_LOST = 1 << 5
TRK_STATUS_REMOVE = 1 << 6
TRK_SITUATION_MASK = 0x07

TRK_SITUATION_DOG_SITTING = 0
TRK_SITUATION_DOG_MOVING = 1
TRK_SITUATION_DOG_POINTED = 2
TRK_SITUATION_DOG_TREED = 3
TRK_SITUATION_DOG_UNKNOWN = 4
TRK_SITUATION_UNDEFINED = 0xFF

TRK_ASSET_TYPE_TRACKER = 0
TRK_ASSET_TYPE_DOG = 1

# semicircles = degrees * 2^31 / 180; bradians = degrees * 256 / 360. Both
# exact-in-reverse integer mappings that let neither device carry pi.
TRK_SEMICIRCLES_PER_180DEG = 2 ** 31
TRK_BRADIANS_PER_360DEG = 256


def trk_degrees_to_semicircles(degrees: float) -> int:
    value = int(degrees * (TRK_SEMICIRCLES_PER_180DEG / 180.0))
    return value & 0xFFFFFFFF


def trk_semicircles_to_degrees(semicircles: int) -> float:
    signed = semicircles - U32_WRAP if semicircles >= (1 << 31) else semicircles
    return signed * (180.0 / TRK_SEMICIRCLES_PER_180DEG)


def trk_degrees_to_bradians(degrees: float) -> int:
    # Rounded, not truncated: the profile's own worked example (equation 5)
    # rounds 42.67 up to 43 = 0x2B, and at this field's coarse ~1.4-degree
    # resolution truncation would silently bias every conversion downward.
    return round(degrees * (TRK_BRADIANS_PER_360DEG / 360.0)) & 0xFF


def trk_bradians_to_degrees(bradians: int) -> float:
    return bradians * (360.0 / TRK_BRADIANS_PER_360DEG)


def _trk_index_byte(asset_index: int) -> int:
    if not 0 <= asset_index < TRK_MAX_ASSETS:
        raise ValueError(f"asset index {asset_index} is not 0..31")
    # Reserved top 3 bits are 0x7 on every page carrying an asset index.
    return (asset_index & TRK_ASSET_INDEX_MASK) | 0xE0


def encode_trk_location_1(asset_index: int, distance_m: int, bearing_brad: int,
                          status: int, latitude_semi: int) -> bytes:
    lat_lo = latitude_semi & 0xFFFF
    return bytes([
        PAGE_TRK_LOCATION_1,
        _trk_index_byte(asset_index),
        distance_m & 0xFF, (distance_m >> 8) & 0xFF,
        bearing_brad & 0xFF,
        status & 0xFF,
        lat_lo & 0xFF, (lat_lo >> 8) & 0xFF,
    ])


def decode_trk_location_1(payload: bytes) -> dict:
    lat_lo = _rd_le16(payload, 6)
    return {
        "page": payload[0],
        "asset_index": payload[1] & TRK_ASSET_INDEX_MASK,
        "distance_m": _rd_le16(payload, 2),
        "bearing_brad": payload[4],
        "status": payload[5],
        "latitude_semi_lo16": lat_lo,
    }


def encode_trk_location_2(asset_index: int, latitude_semi: int,
                          longitude_semi: int) -> bytes:
    lat_hi = (latitude_semi >> 16) & 0xFFFF
    lon = longitude_semi & 0xFFFFFFFF
    return bytes([
        PAGE_TRK_LOCATION_2,
        _trk_index_byte(asset_index),
        lat_hi & 0xFF, (lat_hi >> 8) & 0xFF,
        lon & 0xFF, (lon >> 8) & 0xFF, (lon >> 16) & 0xFF, (lon >> 24) & 0xFF,
    ])


def decode_trk_location_2(payload: bytes) -> dict:
    lon = (payload[4] | (payload[5] << 8) | (payload[6] << 16)
           | (payload[7] << 24))
    if lon >= (1 << 31):
        lon -= U32_WRAP
    return {
        "page": payload[0],
        "asset_index": payload[1] & TRK_ASSET_INDEX_MASK,
        "latitude_semi_hi16": _rd_le16(payload, 2),
        "longitude_semi": lon,
    }


def trk_combine_latitude(loc1: dict, loc2: dict) -> int:
    """Join the two halves latitude is split across; see the module note."""
    raw = loc1["latitude_semi_lo16"] | (loc2["latitude_semi_hi16"] << 16)
    return raw - U32_WRAP if raw >= (1 << 31) else raw


def encode_trk_no_assets() -> bytes:
    return bytes([PAGE_TRK_NO_ASSETS]) + bytes([INVALID_U8] * 7)


def encode_trk_ident_1(asset_index: int, colour: int, name: bytes) -> bytes:
    return bytes([PAGE_TRK_IDENT_1, _trk_index_byte(asset_index), colour & 0xFF]
                 ) + (name[:5]).ljust(5, b"\x00")


def decode_trk_ident_1(payload: bytes) -> dict:
    return {
        "page": payload[0],
        "asset_index": payload[1] & TRK_ASSET_INDEX_MASK,
        "colour": payload[2],
        "name_lo": payload[3:8],
    }


def encode_trk_ident_2(asset_index: int, asset_type: int, name: bytes) -> bytes:
    return bytes([PAGE_TRK_IDENT_2, _trk_index_byte(asset_index),
                  asset_type & 0xFF]) + (name[5:10]).ljust(5, b"\x00")


def decode_trk_ident_2(payload: bytes) -> dict:
    return {
        "page": payload[0],
        "asset_index": payload[1] & TRK_ASSET_INDEX_MASK,
        "asset_type": payload[2],
        "name_hi": payload[3:8],
    }


def encode_trk_disconnect() -> bytes:
    return bytes([PAGE_TRK_DISCONNECT]) + bytes([INVALID_U8] * 7)


_TRK_DECODERS = {
    PAGE_TRK_LOCATION_1: decode_trk_location_1,
    PAGE_TRK_LOCATION_2: decode_trk_location_2,
    PAGE_TRK_IDENT_1: decode_trk_ident_1,
    PAGE_TRK_IDENT_2: decode_trk_ident_2,
}


# ---------------------------------------------------------------------------
# Light Electric Vehicle, device type 0x14
#
# Mirror of radiant/src/profiles/radiant_profile_lev.c (ANT+ LEV device
# profile Rev 1.1, tables 5-2 to 5-16). Four main pages rotate at 4 Hz:
# 1, 2 (or 34), 3, then page 4/5 or a common page. Speed rides pages 1, 2/34
# and 3 as a 12-bit field whose byte's high nibble is reserved (0xF) - the
# same 1.5-byte layout as remaining range, fuel consumption, charge cycles
# and wheel circumference. Page 4's byte [3] finishes TWO such fields: bits
# 3..0 the cycle count (low byte [2]), bits 7..4 fuel (low byte [4]).
# Page 16 travels the other way, display to LEV, acknowledged. Page 0xFB is
# RadiANT's own optional addition, provisional.
# ---------------------------------------------------------------------------

LEV_DEVICE_TYPE = 0x14
LEV_PERIOD = 8192          # 4 Hz, the profile's one rate
LEV_PERIODS = (LEV_PERIOD,)
LEV_RF_FREQ = 57
LEV_TRANS_TYPE = 0x05

PAGE_LEV_SPEED_SYSTEM_1 = 0x01
PAGE_LEV_SPEED_DISTANCE = 0x02
PAGE_LEV_SPEED_SYSTEM_2 = 0x03
PAGE_LEV_BATTERY = 0x04
PAGE_LEV_CAPABILITIES = 0x05
PAGE_LEV_DISPLAY = 0x10
PAGE_LEV_SPEED_DISTANCE_2 = 0x22
PAGE_LEV_EBIKE = 0xFB          # RadiANT, provisional: docs/device-profiles.md 3.6

LEV_WHEEL_NOT_SET = 0xFFF      # page 16, see radiant_profile_lev.h
LEV_TRAVEL_MODE_UNSET = 0xFF   # page 16
LEV_ASSIST_PCT_UNKNOWN = 0xFF  # page 3
LEV_SOC_EMPTY_WARNING = 0x80   # page 3 byte [1] bit 7

LEV_EBIKE_MARKER = 0x52        # page 0xFB byte [1]; the number alone is not unique
LEV_EBIKE_VERSION = 1          # byte [2]
LEV_MOTOR_W_UNKNOWN = -0x8000
LEV_MOTOR_W_MIN = -0x7FFD      # 0x8001 and 0x8002 are read as unknown too
LEV_MOTOR_ENERGY_J = 10        # joules per count
LEV_CHARGER = {0: "unknown", 1: "not connected", 2: "connected", 3: "charging"}
LEV_WALK_ASSIST = {0: "unknown", 1: "inactive", 2: "active"}

LEV_SYS_TURN_RIGHT = 0x01      # also page 16's command bits 3..0
LEV_SYS_TURN_LEFT = 0x02
LEV_SYS_HIGH_BEAM = 0x04
LEV_SYS_LIGHT_ON = 0x08
LEV_SYS_THROTTLE = 0x10        # status only, not a command

LEV_ERRORS = {0: "none", 1: "battery", 2: "drive train",
              3: "battery end of life", 4: "overheating"}
LEV_TEMPERATURES = {0: "unknown", 1: "cold", 2: "cold/warm", 3: "warm",
                    4: "warm/hot", 5: "hot"}

# Table 6-1: the recommended settings for n supported modes, which are also
# the upper bound of each group.
LEV_MODE_SETTINGS = {
    1: (7,), 2: (3, 7), 3: (2, 4, 7), 4: (1, 3, 5, 7), 5: (1, 2, 3, 5, 7),
    6: (1, 2, 3, 4, 5, 7), 7: (1, 2, 3, 4, 5, 6, 7),
}


def lev_mode_group(n_supported: int, mode: int) -> int:
    """Which of n settings a received travel mode 1..7 falls in (0-based)."""
    if n_supported not in LEV_MODE_SETTINGS or not 1 <= mode <= 7:
        raise ValueError(f"no group for mode {mode} of {n_supported}")
    for index, upper in enumerate(LEV_MODE_SETTINGS[n_supported]):
        if mode <= upper:
            return index
    raise AssertionError("unreachable: every row ends at 7")


def _lev_put12(value: int, name: str) -> list:
    if not 0 <= value <= 0xFFF:
        raise ValueError(f"{name} {value} does not fit 12 bits")
    return [value & 0xFF, 0xF0 | ((value >> 8) & 0x0F)]


LEV_TRAVEL_MODE_RESERVED = 0xC0  # Table 5-4, 5-13
LEV_SYSTEM_RESERVED = 0xE0       # Table 5-5
LEV_TEMP_LEVEL_RESERVED = 6      # temperature levels 6 and 7


def _lev_check_state(travel_mode: int, system: int, gear: int) -> None:
    """Pages 1 and 3: the reserved bits radiant_profile_lev.c refuses."""
    if not 0 <= travel_mode <= 0xFF or travel_mode & LEV_TRAVEL_MODE_RESERVED:
        raise ValueError(f"travel mode 0x{travel_mode:X} sets reserved bits 7..6")
    if not 0 <= system <= 0xFF or system & LEV_SYSTEM_RESERVED:
        raise ValueError(f"system state 0x{system:X} sets reserved bits 7..5")
    if not 0 <= gear <= 0xFF:
        raise ValueError(f"gear state {gear} is not a byte")


def _lev_get12(payload: bytes, offset: int) -> int:
    return payload[offset] | ((payload[offset + 1] & 0x0F) << 8)


def lev_pack_temperature(motor_alert: bool, motor_level: int,
                         battery_alert: bool, battery_level: int) -> int:
    return ((0x80 if motor_alert else 0) | ((motor_level & 7) << 4)
            | (0x08 if battery_alert else 0) | (battery_level & 7))


def lev_pack_travel_mode(assist: int, regen: int) -> int:
    return ((assist & 7) << 3) | (regen & 7)


def lev_pack_gear(gears_exist: bool, manual: bool, rear: int, front: int) -> int:
    return ((0x80 if gears_exist else 0) | (0x40 if manual else 0)
            | ((rear & 0x0F) << 2) | (front & 0x03))


def lev_pack_command(rear: int, front: int, flags: int) -> int:
    return ((rear & 0x0F) << 6) | ((front & 0x03) << 4) | (flags & 0x0F)


def _lev_state(travel_mode: int, system: int, gear: int) -> dict:
    return {
        "assist_level": (travel_mode >> 3) & 7,
        "regen_level": travel_mode & 7,
        "turn_right": bool(system & LEV_SYS_TURN_RIGHT),
        "turn_left": bool(system & LEV_SYS_TURN_LEFT),
        "high_beam": bool(system & LEV_SYS_HIGH_BEAM),
        "light_on": bool(system & LEV_SYS_LIGHT_ON),
        "throttle_on": bool(system & LEV_SYS_THROTTLE),
        "gears_exist": bool(gear & 0x80),
        "gear_manual": bool(gear & 0x40),
        "rear_gear": (gear >> 2) & 0x0F,
        "front_gear": gear & 0x03,
    }


def _lev_speed(payload: bytes) -> float:
    return _lev_get12(payload, 6) / 10.0


def encode_lev_page1(temperature: int, travel_mode: int, system: int,
                     gear: int, error: int, speed_01kmh: int) -> bytes:
    _lev_check_state(travel_mode, system, gear)
    if (not 0 <= temperature <= 0xFF
            or (temperature >> 4) & 7 >= LEV_TEMP_LEVEL_RESERVED
            or temperature & 7 >= LEV_TEMP_LEVEL_RESERVED):
        raise ValueError(f"temperature 0x{temperature:X} has a reserved level")
    return bytes([PAGE_LEV_SPEED_SYSTEM_1, temperature, travel_mode, system,
                  gear, error] + _lev_put12(speed_01kmh, "speed"))


def decode_lev_page1(payload: bytes) -> dict:
    t = payload[1]
    result = {
        "page": payload[0],
        "motor_overheat": bool(t & 0x80),
        "motor_temperature": LEV_TEMPERATURES.get((t >> 4) & 7, "reserved"),
        "battery_overheat": bool(t & 0x08),
        "battery_temperature": LEV_TEMPERATURES.get(t & 7, "reserved"),
        "error": payload[5],
        "error_name": LEV_ERRORS.get(payload[5], "manufacturer" if payload[5] >= 16
                                     else "reserved"),
        "speed_kmh": _lev_speed(payload),
    }
    result.update(_lev_state(payload[2], payload[3], payload[4]))
    return result


def encode_lev_page2(odometer_001km: int, range_km: int,
                     speed_01kmh: int) -> bytes:
    if not 0 <= odometer_001km <= 0xFFFFFF:
        raise ValueError(f"odometer {odometer_001km} does not fit 24 bits")
    return bytes([PAGE_LEV_SPEED_DISTANCE, odometer_001km & 0xFF,
                  (odometer_001km >> 8) & 0xFF, (odometer_001km >> 16) & 0xFF]
                 + _lev_put12(range_km, "range") + _lev_put12(speed_01kmh, "speed"))


def encode_lev_page34(odometer_001km: int, fuel_01whkm: int,
                      speed_01kmh: int) -> bytes:
    raw = bytearray(encode_lev_page2(odometer_001km, fuel_01whkm, speed_01kmh))
    raw[0] = PAGE_LEV_SPEED_DISTANCE_2
    return bytes(raw)


def _lev_odometer_km(payload: bytes) -> float:
    return (payload[1] | (payload[2] << 8) | (payload[3] << 16)) / 100.0


def decode_lev_page2(payload: bytes) -> dict:
    rng = _lev_get12(payload, 4)
    return {"page": payload[0], "odometer_km": _lev_odometer_km(payload),
            "range_km": rng if rng else None, "speed_kmh": _lev_speed(payload)}


def decode_lev_page34(payload: bytes) -> dict:
    fuel = _lev_get12(payload, 4)
    return {"page": payload[0], "odometer_km": _lev_odometer_km(payload),
            "fuel_wh_per_km": fuel / 10.0 if fuel else None,
            "speed_kmh": _lev_speed(payload)}


def encode_lev_page3(soc_pct: int, battery_empty: bool, travel_mode: int,
                     system: int, gear: int, assist_pct: int,
                     speed_01kmh: int) -> bytes:
    if not 0 <= soc_pct <= 100:
        raise ValueError(f"state of charge {soc_pct} is not 0..100")
    if not (0 <= assist_pct <= 100 or assist_pct == LEV_ASSIST_PCT_UNKNOWN):
        raise ValueError(f"assist {assist_pct} is not 0..100 or 0xFF (unknown)")
    _lev_check_state(travel_mode, system, gear)
    return bytes([PAGE_LEV_SPEED_SYSTEM_2,
                  (LEV_SOC_EMPTY_WARNING if battery_empty else 0) | soc_pct,
                  travel_mode, system, gear, assist_pct]
                 + _lev_put12(speed_01kmh, "speed"))


def decode_lev_page3(payload: bytes) -> dict:
    result = {
        "page": payload[0],
        "soc_pct": payload[1] & 0x7F,
        "battery_empty": bool(payload[1] & LEV_SOC_EMPTY_WARNING),
        "assist_pct": None if payload[5] == LEV_ASSIST_PCT_UNKNOWN else payload[5],
        "speed_kmh": _lev_speed(payload),
    }
    result.update(_lev_state(payload[2], payload[3], payload[4]))
    return result


def encode_lev_page4(charge_cycles: int, fuel_01whkm: int,
                     voltage_quarter_v: int, charge_distance_01km: int) -> bytes:
    if not 0 <= charge_cycles <= 0xFFF or not 0 <= fuel_01whkm <= 0xFFF:
        raise ValueError("charge cycles and fuel are 12-bit fields")
    if not 0 <= voltage_quarter_v <= 0xFF:
        raise ValueError(f"voltage {voltage_quarter_v} (1/4 V) does not fit 8 bits")
    if not 0 <= charge_distance_01km <= 0xFFFF:
        raise ValueError(f"charge distance {charge_distance_01km} does not fit 16 bits")
    return bytes([PAGE_LEV_BATTERY, INVALID_U8, charge_cycles & 0xFF,
                  (((fuel_01whkm >> 8) & 0x0F) << 4) | ((charge_cycles >> 8) & 0x0F),
                  fuel_01whkm & 0xFF, voltage_quarter_v & 0xFF,
                  charge_distance_01km & 0xFF, (charge_distance_01km >> 8) & 0xFF])


def decode_lev_page4(payload: bytes) -> dict:
    cycles = payload[2] | ((payload[3] & 0x0F) << 8)
    fuel = payload[4] | ((payload[3] >> 4) << 8)
    dist = _rd_le16(payload, 6)
    return {
        "page": payload[0],
        "charge_cycles": cycles if cycles else None,
        "fuel_wh_per_km": fuel / 10.0 if fuel else None,
        "battery_v": payload[5] / 4.0 if payload[5] else None,
        "charge_distance_km": dist / 10.0 if dist else None,
    }


def encode_lev_page5(assist_modes: int, regen_modes: int, wheel_mm: int) -> bytes:
    return bytes([PAGE_LEV_CAPABILITIES, INVALID_U8,
                  lev_pack_travel_mode(assist_modes, regen_modes)]
                 + _lev_put12(wheel_mm, "wheel circumference")
                 + [INVALID_U8] * 3)


def decode_lev_page5(payload: bytes) -> dict:
    wheel = _lev_get12(payload, 3)
    return {"page": payload[0], "assist_modes": (payload[2] >> 3) & 7,
            "regen_modes": payload[2] & 7,
            "wheel_mm": wheel if wheel else None}


def encode_lev_display(wheel_mm: int, travel_mode: int, command: int,
                       manufacturer_id: int) -> bytes:
    if command & 0xFC00:
        raise ValueError(f"command 0x{command:04X} sets reserved bits 15..10")
    if not 0 <= command <= 0xFFFF:
        raise ValueError(f"command {command} does not fit 16 bits")
    if travel_mode != LEV_TRAVEL_MODE_UNSET and (
            not 0 <= travel_mode <= 0xFF or travel_mode & LEV_TRAVEL_MODE_RESERVED):
        raise ValueError(f"travel mode 0x{travel_mode:X} sets reserved bits 7..6")
    if not 0 <= manufacturer_id <= 0xFFFF:
        raise ValueError(f"manufacturer id {manufacturer_id} does not fit 16 bits")
    return bytes([PAGE_LEV_DISPLAY] + _lev_put12(wheel_mm, "wheel circumference")
                 + [travel_mode, command & 0xFF, (command >> 8) & 0xFF,
                    manufacturer_id & 0xFF, (manufacturer_id >> 8) & 0xFF])


def decode_lev_display(payload: bytes) -> dict:
    wheel = _lev_get12(payload, 1)
    command = _rd_le16(payload, 4)
    result = {
        "page": payload[0],
        "wheel_mm": None if wheel == LEV_WHEEL_NOT_SET else wheel,
        "travel_mode_set": payload[3] != LEV_TRAVEL_MODE_UNSET,
        "rear_gear": (command >> 6) & 0x0F,
        "front_gear": (command >> 4) & 0x03,
        "light_on": bool(command & LEV_SYS_LIGHT_ON),
        "high_beam": bool(command & LEV_SYS_HIGH_BEAM),
        "turn_left": bool(command & LEV_SYS_TURN_LEFT),
        "turn_right": bool(command & LEV_SYS_TURN_RIGHT),
        "manufacturer_id": _rd_le16(payload, 6),
    }
    if result["travel_mode_set"]:
        result["assist_level"] = (payload[3] >> 3) & 7
        result["regen_level"] = payload[3] & 7
    return result


def encode_lev_ebike(charger: int, walk_assist: int, motor_w,
                     motor_energy: int) -> bytes:
    """Page 0xFB, RadiANT e-bike status (provisional). motor_w in watts,
    negative while regenerating, or None for no value; motor_energy the u16
    accumulator in 10 J."""
    w = LEV_MOTOR_W_UNKNOWN if motor_w is None else motor_w
    if charger not in LEV_CHARGER or walk_assist not in LEV_WALK_ASSIST:
        raise ValueError(f"charger {charger} or walk assist {walk_assist} is not defined")
    if w != LEV_MOTOR_W_UNKNOWN and not LEV_MOTOR_W_MIN <= w <= 0x7FFF:
        raise ValueError(f"motor power {w} W does not fit")
    if not 0 <= motor_energy <= 0xFFFF:
        raise ValueError(f"motor energy {motor_energy} does not fit 16 bits")
    return bytes([PAGE_LEV_EBIKE, LEV_EBIKE_MARKER, LEV_EBIKE_VERSION,
                  charger | (walk_assist << 2), w & 0xFF, (w >> 8) & 0xFF,
                  motor_energy & 0xFF, motor_energy >> 8])


def decode_lev_ebike(payload: bytes) -> dict:
    """A 0xFB with another marker or version is somebody else's page, and
    comes back raw like any unknown page. motor_energy is None whenever
    motor_w is: the accumulator means nothing without it."""
    if payload[1] != LEV_EBIKE_MARKER or payload[2] != LEV_EBIKE_VERSION:
        return {"page": payload[0], "raw": payload}
    w = _rd_le16(payload, 4)
    w = w - 0x10000 if w >= 0x8000 else w
    known = w >= LEV_MOTOR_W_MIN
    return {
        "page": payload[0],
        "charger": LEV_CHARGER[payload[3] & 3],
        "walk_assist": LEV_WALK_ASSIST.get((payload[3] >> 2) & 3, "unknown"),
        "motor_w": w if known else None,
        "motor_energy": _rd_le16(payload, 6) if known else None,
    }


def lev_motor_energy_delta_j(now: int, before: int) -> int:
    """Joules between two motor_energy readings, negative for net
    regeneration: a SIGNED 16-bit difference, unlike delta_u16()."""
    d = (now - before) & 0xFFFF
    return (d - 0x10000 if d >= 0x8000 else d) * LEV_MOTOR_ENERGY_J


_LEV_DECODERS = {
    PAGE_LEV_SPEED_SYSTEM_1: decode_lev_page1,
    PAGE_LEV_SPEED_DISTANCE: decode_lev_page2,
    PAGE_LEV_SPEED_SYSTEM_2: decode_lev_page3,
    PAGE_LEV_BATTERY: decode_lev_page4,
    PAGE_LEV_CAPABILITIES: decode_lev_page5,
    PAGE_LEV_DISPLAY: decode_lev_display,
    PAGE_LEV_SPEED_DISTANCE_2: decode_lev_page34,
    PAGE_LEV_EBIKE: decode_lev_ebike,
}


# ---------------------------------------------------------------------------
# Controls, device type 0x10
#
# Mirror of src/profiles/radiant_profile_controls.c (ANT+ Device Profile - Controls
# Rev 2.0, tables 6-1/6-2, 9-1, 9-2, 9-8, 9-9). Scope is the command surface
# only (page 16 audio/video, page 73 generic); see radiant_profile_controls.h for the
# rest of the 64-page document.
#
# The sequence number is SHARED across page 16 and page 73 - one counter, not
# one per page type. Page 73's command field is 16 bits (table 9-8's value
# range, 0..65535 with 65535 = "No Command"), despite table 9-9's length
# column saying otherwise.
# ---------------------------------------------------------------------------

CTRL_DEVICE_TYPE = 0x10
CTRL_PERIOD = 8192          # 4 Hz, the profile's one permitted rate
CTRL_PERIODS = (CTRL_PERIOD,)
CTRL_RF_FREQ = 57

PAGE_CTRL_AV_COMMAND = 0x10
PAGE_CTRL_GENERIC = 0x49

CTRL_AV_AUDIO = 0
CTRL_AV_VIDEO = 1

CTRL_AV_CMD_RESERVED = 0
CTRL_AV_CMD_PLAY = 1
CTRL_AV_CMD_PAUSE = 2
CTRL_AV_CMD_STOP = 3
CTRL_AV_CMD_VOLUME_UP = 4
CTRL_AV_CMD_VOLUME_DOWN = 5
CTRL_AV_CMD_MUTE = 6
CTRL_AV_CMD_TRACK_AHEAD = 7
CTRL_AV_CMD_TRACK_BACK = 8
CTRL_AV_CMD_REPEAT_TRACK = 9
CTRL_AV_CMD_REPEAT_ALL = 10
CTRL_AV_CMD_REPEAT_OFF = 11
CTRL_AV_CMD_SHUFFLE_TRACKS = 12
CTRL_AV_CMD_SHUFFLE_ALBUMS = 13
CTRL_AV_CMD_SHUFFLE_OFF = 14
CTRL_AV_CMD_FAST_FORWARD = 15
CTRL_AV_CMD_FAST_REWIND = 16
CTRL_AV_CMD_CUSTOM_REPEAT = 17
CTRL_AV_CMD_CUSTOM_SHUFFLE = 18
CTRL_AV_CMD_RECORD = 19

CTRL_AV_VOLUME_DEFAULT = INVALID_U8
CTRL_SERIAL_UNKNOWN = 0xFFFF

CTRL_GENERIC_MENU_UP = 0
CTRL_GENERIC_MENU_DOWN = 1
CTRL_GENERIC_MENU_SELECT = 2
CTRL_GENERIC_MENU_BACK = 3
CTRL_GENERIC_HOME = 4
CTRL_GENERIC_START = 32
CTRL_GENERIC_STOP = 33
CTRL_GENERIC_RESET = 34
CTRL_GENERIC_LENGTH = 35
CTRL_GENERIC_LAP = 36
CTRL_GENERIC_CUSTOM_MIN = 32768
CTRL_GENERIC_CUSTOM_MAX = 65534
CTRL_GENERIC_NO_COMMAND = 0xFFFF


def _ctrl_generic_ok(command: int) -> bool:
    if 0 <= command <= CTRL_GENERIC_HOME:
        return True
    if CTRL_GENERIC_START <= command <= CTRL_GENERIC_LAP:
        return True
    if CTRL_GENERIC_CUSTOM_MIN <= command <= CTRL_GENERIC_CUSTOM_MAX:
        return True
    return command == CTRL_GENERIC_NO_COMMAND


def encode_ctrl_av(serial_number: int, sequence: int, av: bool, command: int,
                   volume_percent: int = CTRL_AV_VOLUME_DEFAULT) -> bytes:
    if not 0 <= command <= 0x7F:
        raise ValueError("command number is 7 bits; bit 7 of byte [7] is the "
                         "audio/video flag")
    return bytes([
        PAGE_CTRL_AV_COMMAND,
        serial_number & 0xFF, (serial_number >> 8) & 0xFF,
        sequence & 0xFF,
        INVALID_U8, INVALID_U8,
        volume_percent & 0xFF,
        (command & 0x7F) | (0x80 if av else 0),
    ])


def decode_ctrl_av(payload: bytes) -> dict:
    return {
        "page": payload[0],
        "serial_number": _rd_le16(payload, 1),
        "sequence": payload[3],
        "volume_percent": payload[6],
        "av": bool(payload[7] & 0x80),
        "command": payload[7] & 0x7F,
    }


def encode_ctrl_generic(slave_serial: int, slave_manufacturer_id: int,
                        sequence: int, command: int) -> bytes:
    if not _ctrl_generic_ok(command):
        raise ValueError(f"generic command {command} is reserved on this "
                         "profile (table 9-8)")
    return bytes([
        PAGE_CTRL_GENERIC,
        slave_serial & 0xFF, (slave_serial >> 8) & 0xFF,
        slave_manufacturer_id & 0xFF, (slave_manufacturer_id >> 8) & 0xFF,
        sequence & 0xFF,
        command & 0xFF, (command >> 8) & 0xFF,
    ])


def decode_ctrl_generic(payload: bytes) -> dict:
    return {
        "page": payload[0],
        "slave_serial": _rd_le16(payload, 1),
        "slave_manufacturer_id": _rd_le16(payload, 3),
        "sequence": payload[5],
        "command": _rd_le16(payload, 6),
    }


_CTRL_DECODERS = {
    PAGE_CTRL_AV_COMMAND: decode_ctrl_av,
    PAGE_CTRL_GENERIC: decode_ctrl_generic,
}


# ---------------------------------------------------------------------------
# Bike Radar, device type 0x28
#
# Mirror of radiant/src/profiles/radiant_profile_radar.c (ANT+ Device Profile -
# Bike Radar Rev 2.1, deprecated; cross-checked on air against Garmin Varia
# RTL510 / RTL515 / RearVue 820, archive/captures/radio/2026-11-25-varia-*).
#
# Pages 48/49 pack four targets: threat 2 bits each (byte 1), side 2 bits each
# (byte 2), range 6 bits each across bytes 3-5 (3.125 m steps), closing speed
# 4 bits each in bytes 6-7 (3.04 m/s steps). Codes are kept on the wire scale;
# a threat-0 target is "no target" and a display must not decode the rest.
# Page 1 byte 1 reserved bits: 0x3F per spec, 0x00 on "legacy" sensors -
# both decode. Page 2's reserved bits are printed "0x1F" for a 6-bit field.
# ---------------------------------------------------------------------------

RDR_DEVICE_TYPE = 0x28
RDR_PERIOD = 4084           # ~8.02 Hz; measured 4084.0 on all three units
RDR_PERIODS = (RDR_PERIOD,)
RDR_RF_FREQ = 57
RDR_TRANS_TYPE = 0x05

PAGE_RDR_STATUS = 0x01
PAGE_RDR_COMMAND = 0x02
PAGE_RDR_TARGETS_A = 0x30
PAGE_RDR_TARGETS_B = 0x31
PAGE_COMMON_ERROR = 0x57     # common page 87
PAGE_COMMON_REQUEST = 0x46   # common page 70

RDR_RANGE_STEP_M = 3.125
RDR_SPEED_STEP_MPS = 3.04
RDR_THREAT = {0: "none", 1: "approach", 2: "fast approach", 3: "reserved"}
RDR_SIDE = {0: "behind", 1: "right", 2: "left", 3: "reserved"}
RDR_STATE = {0: "broadcasting", 1: "shutdown requested",
             2: "shutdown aborted", 3: "shutdown forced"}
RDR_CMD_ABORT_SHUTDOWN = 0
RDR_CMD_SHUTDOWN = 1
RDR_CMD_RESERVED_BITS = 0x3F    # radiant_profile_radar.h CMD_RESERVED


def encode_rdr_targets(page: int, targets) -> bytes:
    """targets: up to four (threat, side, range_code, speed_code) tuples."""
    if page not in (PAGE_RDR_TARGETS_A, PAGE_RDR_TARGETS_B):
        raise ValueError(f"not a target page: {page:#x}")
    targets = list(targets) + [(0, 0, 0, 0)] * (4 - len(targets))
    threat = side = rng = 0
    speed = [0, 0]
    for i, (th, sd, rc, sc) in enumerate(targets[:4]):
        th &= 3
        if th == 0:
            sd = rc = sc = 0
        threat |= th << (2 * i)
        side |= (sd & 3) << (2 * i)
        rng |= (rc & 0x3F) << (6 * i)
        speed[i // 2] |= (sc & 0x0F) << (4 * (i % 2))
    return bytes([page, threat, side, rng & 0xFF, (rng >> 8) & 0xFF,
                  (rng >> 16) & 0xFF, speed[0], speed[1]])


def decode_rdr_targets(payload: bytes) -> dict:
    rng = payload[3] | (payload[4] << 8) | (payload[5] << 16)
    base = 1 if payload[0] == PAGE_RDR_TARGETS_A else 5
    targets = []
    for i in range(4):
        threat = (payload[1] >> (2 * i)) & 3
        t = {"index": base + i, "threat": threat,
             "side": (payload[2] >> (2 * i)) & 3,
             "range_code": (rng >> (6 * i)) & 0x3F,
             "speed_code": (payload[6 + i // 2] >> (4 * (i % 2))) & 0x0F,
             "valid": threat != 0}
        t["range_m"] = t["range_code"] * RDR_RANGE_STEP_M
        t["speed_mps"] = round(t["speed_code"] * RDR_SPEED_STEP_MPS, 2)
        targets.append(t)
    return {"page": payload[0], "targets": targets,
            "active": sum(t["valid"] for t in targets)}


def encode_rdr_status(state: int, clear_targets: bool = False,
                      legacy_reserved: bool = False) -> bytes:
    return bytes([PAGE_RDR_STATUS,
                  (state & 3) | (0 if legacy_reserved else 0x3F << 2),
                  0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                  0xFE | (0 if clear_targets else 1)])


def decode_rdr_status(payload: bytes) -> dict:
    return {"page": PAGE_RDR_STATUS, "state": payload[1] & 3,
            "clear_targets": (payload[7] & 1) == 0,
            "legacy_reserved": (payload[1] & 0xFC) == 0}


def encode_rdr_command(command: int,
                       reserved_bits: int = RDR_CMD_RESERVED_BITS) -> bytes:
    if command not in (RDR_CMD_ABORT_SHUTDOWN, RDR_CMD_SHUTDOWN):
        raise ValueError(f"reserved command {command}")
    return bytes([PAGE_RDR_COMMAND, ((reserved_bits & 0x3F) << 2) | command]
                 + [0xFF] * 6)


def decode_rdr_command(payload: bytes) -> dict:
    return {"page": PAGE_RDR_COMMAND, "command": payload[1] & 3,
            "reserved_bits": payload[1] >> 2}


def encode_common_87(component: int, level: int, profile_code: int,
                     mfg_code: int) -> bytes:
    return bytes([PAGE_COMMON_ERROR, 0xFF,
                  (component & 0x0F) | ((level & 3) << 6), profile_code & 0xFF]
                 ) + (mfg_code & 0xFFFFFFFF).to_bytes(4, "little")


def decode_common_87(payload: bytes) -> dict:
    return {"page": PAGE_COMMON_ERROR, "component": payload[2] & 0x0F,
            "level": (payload[2] >> 6) & 3, "profile_code": payload[3],
            "mfg_code": int.from_bytes(payload[4:8], "little")}


def encode_common_70(page: int, count: int = 4, acked: bool = False,
                     descriptor1: int = 0xFF, descriptor2: int = 0xFF,
                     byte1: int = 0xFF) -> bytes:
    return bytes([PAGE_COMMON_REQUEST, byte1, 0xFF, descriptor1, descriptor2,
                  (count & 0x7F) | (0x80 if acked else 0), page, 0x01])


def decode_common_70(payload: bytes) -> dict:
    return {"page": PAGE_COMMON_REQUEST, "requested_page": payload[6],
            "count": payload[5] & 0x7F, "acked": bool(payload[5] & 0x80),
            "descriptor1": payload[3], "descriptor2": payload[4],
            "byte1": payload[1], "command_type": payload[7]}


_RDR_DECODERS = {
    PAGE_RDR_STATUS: decode_rdr_status,
    PAGE_RDR_COMMAND: decode_rdr_command,
    PAGE_RDR_TARGETS_A: decode_rdr_targets,
    PAGE_RDR_TARGETS_B: decode_rdr_targets,
    PAGE_COMMON_ERROR: decode_common_87,
    PAGE_COMMON_REQUEST: decode_common_70,
}

RDR_BACKGROUND_EVERY = 65   # 64 page-48s then one of 80/81/82: all 3 units
RDR_STATUS_EVERY = 2        # page 1 every other message: all 3 units (C5)
RDR_SHUTDOWN_MSGS = 24      # >= 2.5 s
RDR_ABORTED_MSGS = 81       # >= 10 s; units measured 10.0 s
RDR_STAY_ON_DELAY = 12      # Shutdown cmd -> aborted pattern: units 1.52 s
RDR_REQ_COUNT0_COPIES = 5   # page 70 count byte 0x00: units send 5 (C4)


class RadarMaster:
    """Mirror of radiant_profile_radar_next(): which page a radar sends next.

    common: {0x50: payload, 0x51: payload, 0x52: payload}. Targets are
    (threat, side, range_code, speed_code) tuples; threat-0 ones dropped.
    next() returns a payload, or None once the shutdown pattern has ended
    (power off)."""

    def __init__(self, common: dict, power_off_on_command: bool = False,
                 legacy_status: bool = False,
                 background_every: int = RDR_BACKGROUND_EVERY,
                 status_every: int = RDR_STATUS_EVERY):
        self.common = common
        # False = the Rev 2.1 "stay on" answer to a Shutdown command, which
        # every Garmin unit gives (C5); True = Shutdown Requested, power off.
        self.power_off_on_command = power_off_on_command
        self.status_every = min(8, max(2, status_every))
        self.stay_on_wait = 0
        self.pattern_m = 0
        self.legacy_status = legacy_status
        self.background_every = background_every
        self.targets: list = []
        self.error = None           # (component, level, profile, mfg)
        self.detecting = True
        self.state = 0
        self.state_left = 0
        self.off = False
        self.m = 0
        self.since_background = 0
        self.background_next = 0
        self.ab_toggle = False
        self.req_page = 0
        self.req_left = 0

    def set_targets(self, targets) -> None:
        self.targets = [t for t in targets if t[0] & 3][:8]

    def begin_shutdown(self, forced: bool = False) -> None:
        if not self.off:
            self.state = 3 if forced else 1
            self.state_left = RDR_SHUTDOWN_MSGS
            self.pattern_m = 0
            self.stay_on_wait = 0

    def _begin_aborted(self) -> None:
        self.state, self.state_left = 2, RDR_ABORTED_MSGS
        self.pattern_m = 0
        self.stay_on_wait = 0

    def rx(self, payload: bytes) -> bool:
        """A page from a display. True if acted on."""
        if payload[0] == PAGE_RDR_COMMAND:
            cmd = payload[1] & 3
            if cmd == RDR_CMD_SHUTDOWN:
                if self.state in (1, 3):
                    return True
                if self.power_off_on_command:
                    self.begin_shutdown(False)
                elif self.state == 0 and not self.stay_on_wait:
                    self.stay_on_wait = RDR_STAY_ON_DELAY
                return True
            if cmd == RDR_CMD_ABORT_SHUTDOWN:
                if self.state == 1:
                    self._begin_aborted()
                return True
            return False
        if payload[0] == PAGE_COMMON_REQUEST and payload[7] == 0x01:
            page = payload[6]
            if page in (0x50, 0x51, 0x52, PAGE_RDR_STATUS):
                self.req_page = page
                # Count 0 is "invalid"; every Garmin unit sent 5 (C4).
                self.req_left = (payload[5] & 0x7F) or RDR_REQ_COUNT0_COPIES
                return True
        return False

    def _status(self, clear: bool) -> bytes:
        return encode_rdr_status(self.state, clear, self.legacy_status)

    def next(self) -> bytes | None:
        if self.off:
            return None
        self.m += 1
        if self.stay_on_wait:
            self.stay_on_wait -= 1
            if not self.stay_on_wait:
                self._begin_aborted()
                self.state_left += 1    # C: not charged on the entry call
        if self.state != 0:
            if self.state_left == 0:
                if self.state == 2:
                    self.state = 0
                else:
                    self.off = True
                    return None
            else:
                self.state_left -= 1
        if self.state != 0:
            status_slot = self.pattern_m % self.status_every == 0
            self.pattern_m += 1
            if status_slot:
                return self._status(self.state in (1, 3))
        if self.req_left:
            self.req_left -= 1
            if self.req_page == PAGE_RDR_STATUS:
                return self._status(not self.detecting)
            return self.common[self.req_page]
        if self.error is not None:
            return encode_common_87(*self.error)
        if not self.detecting:
            return self._status(True)
        if len(self.targets) > 4:
            self.ab_toggle = not self.ab_toggle
            if self.ab_toggle:
                return encode_rdr_targets(PAGE_RDR_TARGETS_A, self.targets[:4])
            return encode_rdr_targets(PAGE_RDR_TARGETS_B, self.targets[4:8])
        self.ab_toggle = False
        self.since_background += 1
        if self.since_background >= self.background_every:
            self.since_background = 0
            page = (0x50, 0x51, 0x52)[self.background_next]
            self.background_next = (self.background_next + 1) % 3
            return self.common[page]
        return encode_rdr_targets(PAGE_RDR_TARGETS_A, self.targets[:4])


# ---------------------------------------------------------------------------
# Shifting, device type 0x22
# ---------------------------------------------------------------------------
#
# Mirror of radiant/src/profiles/radiant_profile_shift.c. Source: ANT+ Device
# Profile - Shifting Rev 2 (2024, API level 1), sections 8.4-8.14 and 9.3.
# Leader = shifting system (master), follower = display. Reserved fields go
# out at their static value and are never interpreted; reserved values are
# never encoded (ValueError). docs/device-profiles.md 3.20.
# ---------------------------------------------------------------------------

SHF_DEVICE_TYPE = 0x22
SHF_PERIOD = 8192           # 4 Hz
SHF_PERIODS = (SHF_PERIOD,)
SHF_RF_FREQ = 57
SHF_TRANS_TYPE = 0x05
SHF_API_LEVEL = 1

PAGE_SHF_STATUS = 0x01
PAGE_SHF_EVENTS = 0x02
PAGE_SHF_FUNCTIONS = 0x03
PAGE_SHF_TRIM = 0x04
PAGE_SHF_API = 0x05
PAGE_COMMON_MULTI_MANUFACTURER = 0x4E   # common page 78
PAGE_COMMON_MULTI_PRODUCT = 0x4F        # common page 79

SHF_GEAR_REAR_UNKNOWN = 31
SHF_GEAR_FRONT_UNKNOWN = 7
SHF_TRIM_SEQ_UNDEFINED = 0x0F
SHF_EVENT_TYPES = {0: "single press", 1: "double press", 2: "long press",
                   3: "system"}
SHF_EVENT_SYSTEM = 3
SHF_EVENT_CONFIG_CHANGED = 15
SHF_FS_SINGLE, SHF_FS_DOUBLE, SHF_FS_LONG = 0x02, 0x04, 0x08
SHF_FS_MASK = 0x0E
SHF_COMPONENTS = {0: "system", 1: "front derailleur", 2: "rear derailleur",
                  3: "left shifter", 4: "right shifter", 5: "shifter",
                  6: "left extension shifter", 7: "right extension shifter",
                  8: "extension shifter 1", 9: "left extension shifter 2",
                  10: "right extension shifter 2", 11: "extension shifter 2",
                  15: "unknown"}

# Leader cadence: radiant_profile_shift.h.
SHF_EVENT_COPIES = 2
SHF_CHANGE_COPIES = 4
SHF_EVENTS_EVERY = 4
SHF_API_EVERY = 60
SHF_BATTERY_EVERY = 240
SHF_CYCLE = 121             # radiant_profile_sched: 78 at 119, 79 at 120


def _shf_gear_ok(gear: int, unknown: int, total: int) -> bool:
    return gear == unknown or total == 0 or gear < total


def encode_shf_status(event_count: int, gear_rear: int, gear_front: int,
                      total_rear: int, total_front: int, trim_seq: int = 0,
                      invalid_in_rear: int = 0, invalid_out_rear: int = 0,
                      invalid_in_front: int = 0, invalid_out_front: int = 0,
                      fail_rear: int = 0, fail_front: int = 0) -> bytes:
    nibbles = (trim_seq, invalid_in_rear, invalid_out_rear, invalid_in_front,
               invalid_out_front, fail_rear, fail_front)
    if any(not 0 <= v <= 15 for v in nibbles) or not 0 <= gear_rear <= 31 \
            or not 0 <= gear_front <= 7 or not 0 <= total_rear <= 31 \
            or not 0 <= total_front <= 7:
        raise ValueError("field out of range")
    if not _shf_gear_ok(gear_rear, SHF_GEAR_REAR_UNKNOWN, total_rear) or \
            not _shf_gear_ok(gear_front, SHF_GEAR_FRONT_UNKNOWN, total_front):
        raise ValueError("current gear must be below the total")
    return bytes([PAGE_SHF_STATUS, event_count & 0xFF, 0xF0 | trim_seq,
                  gear_rear | (gear_front << 5),
                  total_rear | (total_front << 5),
                  invalid_in_rear | (invalid_out_rear << 4),
                  invalid_in_front | (invalid_out_front << 4),
                  fail_rear | (fail_front << 4)])


def decode_shf_status(payload: bytes) -> dict:
    return {"page": PAGE_SHF_STATUS, "event_count": payload[1],
            "trim_seq": payload[2] & 0x0F,
            "gear_rear": payload[3] & 0x1F, "gear_front": payload[3] >> 5,
            "total_rear": payload[4] & 0x1F, "total_front": payload[4] >> 5,
            "invalid_in_rear": payload[5] & 0x0F,
            "invalid_out_rear": payload[5] >> 4,
            "invalid_in_front": payload[6] & 0x0F,
            "invalid_out_front": payload[6] >> 4,
            "fail_rear": payload[7] & 0x0F, "fail_front": payload[7] >> 4}


def shf_event_valid(event_type: int, event_id: int) -> bool:
    """Table 11: False for a reserved combination a follower must ignore."""
    if not 0 <= event_type <= 3 or not 0 <= event_id <= 15:
        return False
    if event_id == 0:
        return True
    if event_type == SHF_EVENT_SYSTEM:
        return event_id == SHF_EVENT_CONFIG_CHANGED
    return 1 <= event_id <= 8


def encode_shf_events(event_count: int, events) -> bytes:
    """events: up to five (type, id) tuples, most recent first; any
    iterable, read once. More than five is an error, not a truncation."""
    events = list(events)
    if len(events) > 5:
        raise ValueError("five events at most")
    events += [(0, 0)] * (5 - len(events))
    if not all(shf_event_valid(t, i) for t, i in events):
        raise ValueError("reserved event combination")
    return bytes([PAGE_SHF_EVENTS, event_count & 0xFF]
                 + [i | (t << 4) for t, i in events] + [0])


def decode_shf_events(payload: bytes) -> dict:
    events = []
    for b in payload[2:7]:
        t, i = (b >> 4) & 3, b & 0x0F
        events.append({"type": t, "id": i, "valid": shf_event_valid(t, i)})
    return {"page": PAGE_SHF_EVENTS, "event_count": payload[1],
            "events": events}


def encode_shf_functions(flags) -> bytes:
    """flags: up to eight nibbles, function set 1 first (SHF_FS_* bits);
    any iterable, read once. More than eight is an error."""
    flags = list(flags)
    if len(flags) > 8:
        raise ValueError("eight function sets")
    flags += [0] * (8 - len(flags))
    if any(f & ~SHF_FS_MASK for f in flags):
        raise ValueError("bit 0 is unused; only SHF_FS_MASK bits")
    return bytes([PAGE_SHF_FUNCTIONS]
                 + [flags[2 * i] | (flags[2 * i + 1] << 4) for i in range(4)]
                 + [0, 0, 0])


def decode_shf_functions(payload: bytes) -> dict:
    flags = []
    for b in payload[1:5]:
        flags += [b & SHF_FS_MASK, (b >> 4) & SHF_FS_MASK]
    return {"page": PAGE_SHF_FUNCTIONS, "flags": flags}


def encode_shf_trim(trim_seq: int, max_rear: int, max_front: int,
                    trim_rear: int, trim_front: int) -> bytes:
    if not 0 <= trim_seq <= 15 or trim_rear > max_rear or trim_front > max_front:
        raise ValueError("trim index above its outboard-most position")
    return bytes([PAGE_SHF_TRIM, trim_seq, max_rear, max_front, trim_rear,
                  trim_front, 0, 0])


def decode_shf_trim(payload: bytes) -> dict:
    return {"page": PAGE_SHF_TRIM, "trim_seq": payload[1] & 0x0F,
            "max_rear": payload[2], "max_front": payload[3],
            "trim_rear": payload[4], "trim_front": payload[5]}


def encode_shf_api(api_type: int, level: int) -> bytes:
    if api_type not in (0, 1):
        raise ValueError("reserved API level type")
    return bytes([PAGE_SHF_API, api_type]) + (level & 0xFFFFFFFF).to_bytes(
        4, "little") + b"\xff\xff"


def decode_shf_api(payload: bytes) -> dict:
    return {"page": PAGE_SHF_API, "type": payload[1],
            "level": int.from_bytes(payload[2:6], "little")}


def _multi_byte(count: int, component: int) -> int:
    if not 0 <= count <= 15 or not 0 <= component <= 15:
        raise ValueError("count and component are nibbles")
    return 0xFF if count == 0 else count | (component << 4)


def encode_common_78(count: int, component: int, hw_revision: int,
                     manufacturer_id: int, model_number: int) -> bytes:
    """Common page 78, multi-component manufacturer's information."""
    return bytes([PAGE_COMMON_MULTI_MANUFACTURER, 0xFF,
                  _multi_byte(count, component), hw_revision & 0xFF]) + \
        (manufacturer_id & 0xFFFF).to_bytes(2, "little") + \
        (model_number & 0xFFFF).to_bytes(2, "little")


def decode_common_78(payload: bytes) -> dict:
    return {"page": PAGE_COMMON_MULTI_MANUFACTURER,
            "count": payload[2] & 0x0F, "component": payload[2] >> 4,
            "hw_revision": payload[3],
            "manufacturer_id": int.from_bytes(payload[4:6], "little"),
            "model_number": int.from_bytes(payload[6:8], "little")}


def encode_common_79(count: int, component: int, sw_revision_main: int,
                     serial_number: int = 0xFFFFFFFF,
                     sw_revision_supplemental: int = 0xFF) -> bytes:
    """Common page 79, multi-component product information."""
    return bytes([PAGE_COMMON_MULTI_PRODUCT, _multi_byte(count, component),
                  sw_revision_supplemental & 0xFF, sw_revision_main & 0xFF]) + \
        (serial_number & 0xFFFFFFFF).to_bytes(4, "little")


def decode_common_79(payload: bytes) -> dict:
    return {"page": PAGE_COMMON_MULTI_PRODUCT,
            "count": payload[1] & 0x0F, "component": payload[1] >> 4,
            "sw_revision_supplemental": payload[2],
            "sw_revision_main": payload[3],
            "serial_number": int.from_bytes(payload[4:8], "little")}


_SHF_DECODERS = {
    PAGE_SHF_STATUS: decode_shf_status,
    PAGE_SHF_EVENTS: decode_shf_events,
    PAGE_SHF_FUNCTIONS: decode_shf_functions,
    PAGE_SHF_TRIM: decode_shf_trim,
    PAGE_SHF_API: decode_shf_api,
    PAGE_COMMON_MULTI_MANUFACTURER: decode_common_78,
    PAGE_COMMON_MULTI_PRODUCT: decode_common_79,
    PAGE_COMMON_REQUEST: decode_common_70,
}


class ShiftingLeader:
    """Mirror of radiant_profile_shift_next(): which page a shifting system
    sends next, slot for slot, including radiant_profile_sched's 121-message
    cycle (78 at message 119, 79 at 120, one component per cycle).

    components: list of dicts {"id": component id, "hw": , "mfr": ,
    "model": , "sw": , "sw_supp": , "serial": , "battery": None or
    (fractional_voltage, coarse_voltage, status[, operating_time])}."""

    def __init__(self, components, api_level: int = 1, events: bool = True,
                 functions: bool = True, trim: bool = True):
        if api_level not in (0, 1) or not components or len(components) > 8 \
                or any(not 0 <= c["id"] <= 15 for c in components):
            raise ValueError("bad configuration")
        if api_level == 0 and (events or functions or trim):
            raise ValueError("pages 2-4 need API level 1")
        self.components = list(components)
        self.api_level = api_level
        self.events_on, self.functions_on, self.trim_on = events, functions, trim
        self.status = dict(event_count=0, trim_seq=0 if trim else 0x0F,
                           gear_rear=31, gear_front=7, total_rear=0,
                           total_front=0, invalid_in_rear=0,
                           invalid_out_rear=0, invalid_in_front=0,
                           invalid_out_front=0, fail_rear=0, fail_front=0)
        self.event_count = 0
        self.events = [(0, 0)] * 5
        self.flags = [0] * 8
        self.trim = dict(trim_seq=0, max_rear=0, max_front=0, trim_rear=0,
                         trim_front=0)
        self.m = 0
        self.data_slots = 0
        self.data_since_82 = 0
        self.comp_rr = 0
        self.status_left = self.events_left = 0
        self.functions_left = self.trim_left = 0
        self.req = None             # [page, descriptor1, left]
        self.follower_api = None

    # -- state ---------------------------------------------------------
    def set_status(self, **fields) -> bool:
        new = dict(self.status)
        new.update({k: v for k, v in fields.items()
                    if k not in ("event_count", "trim_seq")})
        encode_shf_status(**new)    # raises on an invalid state
        if new == self.status:
            return False
        new["event_count"] = (self.status["event_count"] + 1) & 0xFF
        self.status = new
        self.status_left = SHF_EVENT_COPIES
        return True

    def _push_event(self, event_type: int, event_id: int) -> None:
        self.events = [(event_type, event_id)] + self.events[:4]
        self.event_count = (self.event_count + 1) & 0xFF
        self.events_left = SHF_EVENT_COPIES

    def add_event(self, event_type: int, event_id: int) -> None:
        if not self.events_on:
            raise ValueError("page 2 not supported")
        if event_id == 0 or not shf_event_valid(event_type, event_id):
            raise ValueError("reserved or empty event")
        self._push_event(event_type, event_id)

    def set_functions(self, flags) -> bool:
        if not self.functions_on:
            raise ValueError("page 3 not supported")
        flags = list(flags)
        if len(flags) > 8:
            raise ValueError("eight function sets")
        flags += [0] * (8 - len(flags))
        encode_shf_functions(flags)
        if flags == self.flags:
            return False
        self.flags = flags
        self.functions_left = SHF_CHANGE_COPIES
        if self.events_on:
            self._push_event(SHF_EVENT_SYSTEM, SHF_EVENT_CONFIG_CHANGED)
        return True

    def set_trim(self, max_rear, max_front, trim_rear, trim_front) -> bool:
        if not self.trim_on:
            raise ValueError("page 4 not supported")
        new = dict(trim_seq=self.trim["trim_seq"], max_rear=max_rear,
                   max_front=max_front, trim_rear=trim_rear,
                   trim_front=trim_front)
        encode_shf_trim(**new)
        if new == self.trim:
            return False
        new["trim_seq"] = (self.trim["trim_seq"] + 1) & 0x0F
        self.trim = new
        self.status["trim_seq"] = new["trim_seq"]
        self.trim_left = SHF_CHANGE_COPIES
        return True

    # -- pages ---------------------------------------------------------
    def _find(self, component_id):
        for i, c in enumerate(self.components):
            if c["id"] == component_id:
                return i
        return None

    def _lowest_battery(self):
        best, rank = None, -1
        for i, c in enumerate(self.components):
            if c.get("battery") is None:
                continue
            r = c["battery"][2] if 1 <= c["battery"][2] <= 5 else 0
            if r > rank:
                best, rank = i, r
        return best

    def _p78(self, i):
        c = self.components[i]
        return encode_common_78(len(self.components), c["id"], c["hw"],
                                c["mfr"], c["model"])

    def _p79(self, i):
        c = self.components[i]
        return encode_common_79(len(self.components), c["id"], c["sw"],
                                c.get("serial", 0xFFFFFFFF),
                                c.get("sw_supp", 0xFF))

    def _p82(self, i):
        c = self.components[i]
        frac, coarse, status, *rest = c["battery"]
        n = sum(1 for x in self.components if x.get("battery") is not None)
        return encode_common_82(frac, coarse, status,
                                operating_time=rest[0] if rest else 0,
                                battery_id=n | (c["id"] << 4))

    def _page(self, page, desc1=0):
        if page == PAGE_SHF_STATUS:
            return encode_shf_status(**self.status)
        if page == PAGE_SHF_EVENTS:
            return encode_shf_events(self.event_count, self.events)
        if page == PAGE_SHF_FUNCTIONS:
            return encode_shf_functions(self.flags)
        if page == PAGE_SHF_TRIM:
            return encode_shf_trim(**self.trim)
        if page == PAGE_SHF_API:
            return encode_shf_api(0, self.api_level)
        if page in (PAGE_COMMON_MULTI_MANUFACTURER, PAGE_COMMON_MULTI_PRODUCT):
            i = self.comp_rr if desc1 == 0xFF else self._find(desc1)
            if i is None:
                return None
            return self._p78(i) if page == PAGE_COMMON_MULTI_MANUFACTURER \
                else self._p79(i)
        if page == PAGE_COMMON_BATTERY:
            i = self._lowest_battery() if desc1 == 0xFF else self._find(desc1)
            if i is None or self.components[i].get("battery") is None:
                return None
            return self._p82(i)
        return None

    def _serves(self, page, desc1) -> bool:
        if page == PAGE_SHF_STATUS:
            return True
        if page == PAGE_SHF_EVENTS:
            return self.events_on
        if page == PAGE_SHF_FUNCTIONS:
            return self.functions_on
        if page == PAGE_SHF_TRIM:
            return self.trim_on
        if page == PAGE_SHF_API:
            return self.api_level >= 1 and desc1 == 0
        if page in (PAGE_COMMON_MULTI_MANUFACTURER, PAGE_COMMON_MULTI_PRODUCT):
            return desc1 == 0xFF or self._find(desc1) is not None
        if page == PAGE_COMMON_BATTERY:
            return self._page(page, desc1) is not None
        return False

    def rx(self, payload: bytes) -> bool:
        """A page from the display. True when acted on."""
        if payload[0] == PAGE_SHF_API:
            if payload[1] != 1:
                return False
            self.follower_api = int.from_bytes(payload[2:6], "little")
            return True
        if payload[0] != PAGE_COMMON_REQUEST or payload[7] != 0x01:
            return False
        count = payload[5] & 0x7F      # bit 7 ignored: replies are broadcast
        if count == 0 or not self._serves(payload[6], payload[3]):
            return False
        self.req = [payload[6], payload[3], count]
        return True

    def _data(self) -> bytes:
        n = self.data_slots
        self.data_slots += 1
        # Plain attributes, no getattr/setattr: the race scorer's
        # independence test refuses dynamic references in this module.
        if self.status_left:
            self.status_left -= 1
            return self._page(PAGE_SHF_STATUS)
        if self.events_left:
            self.events_left -= 1
            return self._page(PAGE_SHF_EVENTS)
        if self.functions_left:
            self.functions_left -= 1
            return self._page(PAGE_SHF_FUNCTIONS)
        if self.trim_left:
            self.trim_left -= 1
            return self._page(PAGE_SHF_TRIM)
        if self.api_level >= 1:
            if n % SHF_API_EVERY == SHF_API_EVERY // 2:
                return self._page(PAGE_SHF_API)
            if self.events_on and n % SHF_EVENTS_EVERY == SHF_EVENTS_EVERY - 1:
                return self._page(PAGE_SHF_EVENTS)
        return self._page(PAGE_SHF_STATUS)

    def next(self) -> bytes:
        m = self.m
        self.m = (m + 1) % SHF_CYCLE
        if m == SHF_CYCLE - 2:
            return self._p78(self.comp_rr)
        if m == SHF_CYCLE - 1:
            out = self._p79(self.comp_rr)
            self.comp_rr = (self.comp_rr + 1) % len(self.components)
            return out
        if self.req and self.req[2]:
            out = self._page(self.req[0], self.req[1])
            if out is not None:
                self.req[2] -= 1
                return out
            self.req = None
        if self._lowest_battery() is not None:
            self.data_since_82 += 1
            if self.data_since_82 >= SHF_BATTERY_EVERY:
                self.data_since_82 = 0
                return self._p82(self._lowest_battery())
        return self._data()


# ---------------------------------------------------------------------------
# Fitness Equipment Control (FE-C), device type 0x11
# ---------------------------------------------------------------------------
#
# The mirror of radiant/src/profiles/radiant_profile_fec.c (decode) and
# radiant_profile_fec_tx.c (encode). Until apps/treadmill this type had ONE copy (the
# C decoder, per docs/device-profiles.md 3.16); these functions are the
# second, so the three-copy vocabulary rule now applies to 0x11, asserted
# byte-identical by tools/test_compat_capture.py.
#
# THE PAGE NUMBERS COLLIDE WITH BICYCLE POWER'S AND THE COLLISION IS SILENT -
# module docstring trap 4 (0x10/0x11/0x12 mean different things on different
# device types). That is why decode() dispatches on device_type BEFORE it
# looks at payload[0], and why _FEC_DECODERS is not merged into
# _PAGE_DECODERS.
#
# The grade/incline trap is in radiant_profile_fec_tx.h at length and is not repeated
# here: grade is an unsigned u16 biased by -200.00 %, incline is a plain
# sint16, both are 0.01 %, and their invalid values are 0xFFFF and 0x7FFF
# respectively - each a legal-looking reading of the other.

FEC_DEVICE_TYPE = 0x11
FEC_PERIOD = 8192           # 4 Hz, the profile's one permitted rate
FEC_PERIODS = (FEC_PERIOD,)
FEC_RF_FREQ = 57
FEC_TRANS_TYPE = 5

PAGE_FEC_GENERAL = 0x10           # page 16
PAGE_FEC_SETTINGS = 0x11          # page 17
PAGE_FEC_METABOLIC = 0x12         # page 18
PAGE_FEC_TREADMILL = 0x13         # page 19
PAGE_FEC_TRAINER = 0x19           # page 25
PAGE_FEC_BASIC_RESISTANCE = 0x30  # page 48
PAGE_FEC_TARGET_POWER = 0x31      # page 49
PAGE_FEC_WIND_RESISTANCE = 0x32   # page 50
PAGE_FEC_TRACK_RESISTANCE = 0x33  # page 51
PAGE_FEC_CAPABILITIES = 0x36      # page 54
PAGE_FEC_USER_CONFIG = 0x37       # page 55
PAGE_FEC_REQUEST = 0x46           # page 70
PAGE_FEC_CMD_STATUS = 0x47        # page 71

# Table 8-8, byte 1 bits 0..4.
FEC_TYPE_MASK = 0x1F
FEC_TYPE_TREADMILL = 19
FEC_TYPE_ELLIPTICAL = 20
FEC_TYPE_ROWER = 22
FEC_TYPE_CLIMBER = 23
FEC_TYPE_NORDIC_SKIER = 24
FEC_TYPE_TRAINER = 25

# Table 8-10, bits 0..2 of byte 7's HIGH nibble. Bit 3 of that nibble is the
# lap toggle, which is why the state is masked to three bits and not four.
FEC_STATE_ASLEEP = 1
FEC_STATE_READY = 2
FEC_STATE_IN_USE = 3
FEC_STATE_FINISHED = 4

# Table 8-9, the capabilities nibble of page 16.
FEC_HR_SRC_INVALID = 0
FEC_HR_SRC_ANTPLUS = 1
FEC_HR_SRC_EM_5KHZ = 2
FEC_HR_SRC_CONTACT = 3
FEC_CAP_DISTANCE_ENABLED = 1 << 2
FEC_CAP_VIRTUAL_SPEED = 1 << 3

# Page 54 byte 7. Bit 2 is what unlocks page 51.
FEC_CAP_BASIC_RESISTANCE = 1 << 0
FEC_CAP_TARGET_POWER = 1 << 1
FEC_CAP_SIMULATION = 1 << 2

# Page 51 bytes 5..6: Grade% = raw * 0.01 - 200.00.
FEC_GRADE_ZERO_RAW = 20000
FEC_GRADE_INVALID = 0xFFFF
FEC_GRADE_MIN_CENTI_PCT = -20000
FEC_GRADE_MAX_CENTI_PCT = 20000

# Page 17 bytes 4..5: a plain sint16 with a DIFFERENT sentinel.
FEC_INCLINE_INVALID = 0x7FFF
FEC_INCLINE_MIN_CENTI_PCT = -10000
FEC_INCLINE_MAX_CENTI_PCT = 10000

# Page 50 byte 6 is biased so that 127 on the wire is a still day.
FEC_WIND_SPEED_BIAS = 127

# Page 71 byte 3.
FEC_CMD_STATUS_PASS = 0
FEC_CMD_STATUS_FAIL = 1
FEC_CMD_STATUS_NOT_SUPPORTED = 2
FEC_CMD_STATUS_REJECTED = 3
FEC_CMD_STATUS_PENDING = 4
FEC_CMD_STATUS_UNINITIALISED = 0xFF

# Page 71's status byte by name, for logs and decoders (ant_fec_control.py and
# decode_pcap.py both print it). REJECTED is "understood and refused", which
# is how a refused command is told apart from a lost one.
FEC_CMD_STATUS_NAMES = {
    FEC_CMD_STATUS_PASS: "PASS",
    FEC_CMD_STATUS_FAIL: "FAIL",
    FEC_CMD_STATUS_NOT_SUPPORTED: "NOT_SUPPORTED",
    FEC_CMD_STATUS_REJECTED: "REJECTED",
    FEC_CMD_STATUS_PENDING: "PENDING",
    FEC_CMD_STATUS_UNINITIALISED: "UNINITIALISED",
}

# The FE state field (byte 7 bits 4..6 of pages 16, 19, 25 ...).
FEC_STATE_NAMES = {
    FEC_STATE_ASLEEP: "ASLEEP",
    FEC_STATE_READY: "READY",
    FEC_STATE_IN_USE: "IN_USE",
    FEC_STATE_FINISHED: "FINISHED",
}

# Page 25 bytes 5 and 6's low nibble: 12-bit instantaneous power. 0xFFF
# invalidates the accumulated power in bytes 3..4 as well (Table 8-25).
FEC_INVALID_INST_POWER = 0x0FFF

# Page 19 byte 7, bits 0..1.
FEC_TREADMILL_CAP_NEG_VERTICAL = 1 << 0
FEC_TREADMILL_CAP_POS_VERTICAL = 1 << 1

# Page 70 byte 7.
FEC_REQUEST_CMD_DATA_PAGE = 1
FEC_REQUEST_CMD_ANTFS_SESSION = 2
FEC_REQUEST_CMD_DATA_PAGE_SLAVE = 3
FEC_REQUEST_CMD_DATA_PAGE_SET = 4


def fec_grade_centi_pct(raw: int) -> int | None:
    """Page 51's raw grade in 0.01 %, or None for the flat-ground sentinel.

    None rather than 0 so a caller can tell "the controller said flat" from
    "the controller said nothing"; the FE's own behaviour for both is the same
    (assume flat, section 8.8.4.1), which is why the C side folds them together
    behind a `valid` flag instead.
    """
    if raw == FEC_GRADE_INVALID:
        return None
    return raw - FEC_GRADE_ZERO_RAW


def fec_grade_raw(centi_pct: int) -> int:
    """The inverse, clamped into the representable span rather than wrapped."""
    centi_pct = max(FEC_GRADE_MIN_CENTI_PCT,
                    min(FEC_GRADE_MAX_CENTI_PCT, centi_pct))
    return centi_pct + FEC_GRADE_ZERO_RAW


def _fec_state_byte(capabilities: int, state: int, lap_toggle: bool) -> int:
    """Byte 7: capabilities in the low nibble, state and lap toggle above.

    The state is masked to THREE bits, not four. Table 8-10 numbers the bits
    inside the high nibble and bit 3 of it is the lap toggle, so a four-bit
    state would set the toggle on every value >= 8.
    """
    byte7 = capabilities & 0x0F
    byte7 |= (state & 0x07) << 4
    if lap_toggle:
        byte7 |= 0x80
    return byte7


def encode_fec_general(equipment_type: int, elapsed_time_qs: int,
                       distance_m: int, speed_mm_s: int | None,
                       heart_rate: int | None, state: int,
                       hr_source: int = FEC_HR_SRC_INVALID,
                       distance_enabled: bool = True,
                       virtual_speed: bool = False,
                       lap_toggle: bool = False) -> bytes:
    """Page 16 (0x10), General FE Data - Table 8-7.

    `speed_mm_s` and `heart_rate` take None for "cannot measure" and get the
    all-ones sentinel. `distance_m` does NOT: distance has no invalid value
    (section 8.5.2.3), only the enable bit, so 255 is a real 255 metres.
    """
    caps = hr_source & 0x03
    if distance_enabled:
        caps |= FEC_CAP_DISTANCE_ENABLED
    if virtual_speed:
        caps |= FEC_CAP_VIRTUAL_SPEED
    speed = INVALID_U16 if speed_mm_s is None else _u16(speed_mm_s)
    return bytes([
        PAGE_FEC_GENERAL,
        equipment_type & FEC_TYPE_MASK,
        _u8(elapsed_time_qs),
        _u8(distance_m),
    ]) + _le16(speed) + bytes([
        INVALID_U8 if heart_rate is None else _u8(heart_rate),
        _fec_state_byte(caps, state, lap_toggle),
    ])


def decode_fec_general(payload: bytes) -> dict:
    caps = payload[7] & 0x0F
    speed = _rd_le16(payload, 4)
    return {
        "page": payload[0],
        "equipment_type": payload[1] & FEC_TYPE_MASK,
        "elapsed_time_qs": payload[2],
        "distance_m": payload[3],
        "distance_valid": bool(caps & FEC_CAP_DISTANCE_ENABLED),
        "speed_mm_s": speed,
        "speed_valid": speed != INVALID_U16,
        "speed_virtual": bool(caps & FEC_CAP_VIRTUAL_SPEED),
        "heart_rate": payload[6],
        "heart_rate_valid": payload[6] != INVALID_U8,
        "hr_source": caps & 0x03,
        "state": (payload[7] >> 4) & 0x07,
        "lap_toggle": bool(payload[7] & 0x80),
    }


def encode_fec_settings(cycle_length_cm: int | None,
                        incline_centi_pct: int | None,
                        resistance_half_pct: int | None, state: int,
                        capabilities: int = 0,
                        lap_toggle: bool = False) -> bytes:
    """Page 17 (0x11), General Settings - the incline REPORT.

    `incline_centi_pct` is a plain signed value in 0.01 %, None for the 0x7FFF
    "cannot report an incline" sentinel. Note the sentinel is NOT page 51's
    0xFFFF; see the section header.
    """
    if incline_centi_pct is None:
        incline = FEC_INCLINE_INVALID
    else:
        if not (FEC_INCLINE_MIN_CENTI_PCT <= incline_centi_pct
                <= FEC_INCLINE_MAX_CENTI_PCT):
            raise ValueError("incline is +-100.00 % on page 17 (section "
                             "10.1.2.1); truncating it would produce a number "
                             "a head unit displays without complaint")
        incline = incline_centi_pct & 0xFFFF
    return bytes([
        PAGE_FEC_SETTINGS,
        INVALID_U8, INVALID_U8,
        INVALID_U8 if cycle_length_cm is None else _u8(cycle_length_cm),
    ]) + _le16(incline) + bytes([
        INVALID_U8 if resistance_half_pct is None else _u8(resistance_half_pct),
        _fec_state_byte(capabilities, state, lap_toggle),
    ])


def decode_fec_settings(payload: bytes) -> dict:
    raw = _rd_le16(payload, 4)
    signed = raw - 0x10000 if raw & 0x8000 else raw
    return {
        "page": payload[0],
        "cycle_length_cm": None if payload[3] == INVALID_U8 else payload[3],
        "incline_centi_pct": None if raw == FEC_INCLINE_INVALID else signed,
        "resistance_half_pct": (None if payload[6] == INVALID_U8
                                else payload[6]),
        "capabilities": payload[7] & 0x0F,
        "state": (payload[7] >> 4) & 0x07,
        "lap_toggle": bool(payload[7] & 0x80),
    }


def encode_fec_treadmill(cadence_strides_min: int | None, neg_vertical_dm: int,
                         pos_vertical_dm: int, state: int,
                         capabilities: int = 0,
                         lap_toggle: bool = False) -> bytes:
    """Page 19 (0x13), Specific Treadmill Data.

    Cadence is STRIDES per minute - one stride is two footfalls. BLE RSC
    counts steps, so the two differ by a factor of two.
    """
    return bytes([
        PAGE_FEC_TREADMILL,
        INVALID_U8, INVALID_U8, INVALID_U8,
        INVALID_U8 if cadence_strides_min is None else _u8(cadence_strides_min),
        _u8(neg_vertical_dm),
        _u8(pos_vertical_dm),
        _fec_state_byte(capabilities & 0x03, state, lap_toggle),
    ])


def decode_fec_treadmill(payload: bytes) -> dict:
    return {
        "page": payload[0],
        "cadence_strides_min": (None if payload[4] == INVALID_U8
                                else payload[4]),
        "neg_vertical_dm": payload[5],
        "pos_vertical_dm": payload[6],
        "capabilities": payload[7] & 0x03,
        "state": (payload[7] >> 4) & 0x07,
        "lap_toggle": bool(payload[7] & 0x80),
    }


def decode_fec_trainer(payload: bytes) -> dict:
    """Page 25 (0x19), Specific Trainer/Stationary Bike Data - Table 8-25.

    The mirror of radiant_profile_fec_decode_trainer() in radiant/src/profiles/
    radiant_profile_fec.c. Accumulated power is at bytes 3..4, one byte EARLIER than
    bicycle power page 0x10's. Instantaneous power is 12 bits split across a
    nibble boundary: byte 5 is the low 8 bits, byte 6's LOW nibble the high 4,
    and byte 6's HIGH nibble is the trainer status. 0xFFF condemns both power
    fields, so `power_valid` covers the accumulator too.
    """
    inst = payload[5] | ((payload[6] & 0x0F) << 8)
    return {
        "page": payload[0],
        "event_count": payload[1],
        "cadence": None if payload[2] == INVALID_U8 else payload[2],
        "acc_power": _rd_le16(payload, 3),
        "inst_power": inst,
        "power_valid": inst != FEC_INVALID_INST_POWER,
        "trainer_status": (payload[6] >> 4) & 0x0F,
        "flags": payload[7] & 0x0F,
        "state": (payload[7] >> 4) & 0x07,
        "lap_toggle": bool(payload[7] & 0x80),
    }


def encode_fec_metabolic(mets_centi: int | None, burn_rate_deci: int | None,
                         calories: int, state: int, capabilities: int = 0,
                         lap_toggle: bool = False) -> bytes:
    """Page 18 (0x12), General FE Metabolic."""
    return bytes([PAGE_FEC_METABOLIC, INVALID_U8]) + \
        _le16(INVALID_U16 if mets_centi is None else _u16(mets_centi)) + \
        _le16(INVALID_U16 if burn_rate_deci is None
              else _u16(burn_rate_deci)) + \
        bytes([_u8(calories),
               _fec_state_byte(capabilities, state, lap_toggle)])


def decode_fec_metabolic(payload: bytes) -> dict:
    mets = _rd_le16(payload, 2)
    burn = _rd_le16(payload, 4)
    return {
        "page": payload[0],
        "mets_centi": None if mets == INVALID_U16 else mets,
        "burn_rate_deci": None if burn == INVALID_U16 else burn,
        "calories": payload[6],
        "capabilities": payload[7] & 0x0F,
        "state": (payload[7] >> 4) & 0x07,
        "lap_toggle": bool(payload[7] & 0x80),
    }


def encode_fec_capabilities(max_resistance_n: int | None,
                            capabilities: int) -> bytes:
    """Page 54 (0x36), FE Capabilities. Bit 2 of `capabilities` is Simulation
    mode, which is what tells a controller page 51 will be honoured."""
    return bytes([PAGE_FEC_CAPABILITIES,
                  INVALID_U8, INVALID_U8, INVALID_U8, INVALID_U8]) + \
        _le16(INVALID_U16 if max_resistance_n is None
              else _u16(max_resistance_n)) + \
        bytes([capabilities & 0x0F])


def decode_fec_capabilities(payload: bytes) -> dict:
    maximum = _rd_le16(payload, 5)
    return {
        "page": payload[0],
        "max_resistance_n": None if maximum == INVALID_U16 else maximum,
        "capabilities": payload[7] & 0x0F,
    }


def encode_fec_cmd_status(last_command: int, sequence: int, status: int,
                          data4: bytes = b"\xff\xff\xff\xff") -> bytes:
    """Page 71 (0x47), Command Status.

    `data4` is the COMMAND PAGE'S OWN bytes [4..7], position for position -
    so page 51's grade comes back at bytes 5..6, exactly where the controller
    wrote it, not re-packed.
    """
    if len(data4) != 4:
        raise ValueError("the echo is four bytes: the command's own [4..7]")
    return bytes([PAGE_FEC_CMD_STATUS, _u8(last_command), _u8(sequence),
                  _u8(status)]) + bytes(data4)


def decode_fec_cmd_status(payload: bytes) -> dict:
    return {
        "page": payload[0],
        "last_command": payload[1],
        "sequence": payload[2],
        "status": payload[3],
        "data": bytes(payload[4:8]),
    }


def encode_fec_track_resistance(grade_centi_pct: int | None,
                                rolling_resistance: int = INVALID_U8) -> bytes:
    """Page 51 (0x33), Track Resistance - the incline COMMAND.

    None sends 0xFFFF, which section 8.8.4.1 defines as "assume flat ground".
    `rolling_resistance` is byte 7 and a treadmill must ignore it
    (section 8.8.4.2); it is here so a bench controller can send a realistic
    command rather than a stripped one.
    """
    raw = FEC_GRADE_INVALID if grade_centi_pct is None \
        else fec_grade_raw(grade_centi_pct)
    return bytes([PAGE_FEC_TRACK_RESISTANCE,
                  INVALID_U8, INVALID_U8, INVALID_U8, INVALID_U8]) + \
        _le16(raw) + bytes([_u8(rolling_resistance)])


def decode_fec_track_resistance(payload: bytes) -> dict:
    return {
        "page": payload[0],
        "grade_centi_pct": fec_grade_centi_pct(_rd_le16(payload, 5)),
        "rolling_resistance": (None if payload[7] == INVALID_U8
                               else payload[7]),
    }


def encode_fec_basic_resistance(resistance_half_pct: int) -> bytes:
    """Page 48 (0x30), Basic Resistance: byte 7, 0.5 % units."""
    return bytes([PAGE_FEC_BASIC_RESISTANCE,
                  INVALID_U8, INVALID_U8, INVALID_U8, INVALID_U8, INVALID_U8,
                  INVALID_U8, _u8(resistance_half_pct)])


def decode_fec_basic_resistance(payload: bytes) -> dict:
    return {"page": payload[0], "resistance_half_pct": payload[7]}


def encode_fec_target_power(power_quarter_w: int) -> bytes:
    """Page 49 (0x31), Target Power: bytes 6..7, 0.25 W."""
    return bytes([PAGE_FEC_TARGET_POWER,
                  INVALID_U8, INVALID_U8, INVALID_U8, INVALID_U8,
                  INVALID_U8]) + _le16(_u16(power_quarter_w))


def decode_fec_target_power(payload: bytes) -> dict:
    return {"page": payload[0], "power_quarter_w": _rd_le16(payload, 6)}


def encode_fec_wind_resistance(coefficient_centi: int | None,
                               wind_speed_kph: int | None,
                               drafting_centi: int | None) -> bytes:
    """Page 50 (0x32), Wind Resistance. Byte 6 is BIASED by +127."""
    if wind_speed_kph is None:
        wind = INVALID_U8
    else:
        if not -127 <= wind_speed_kph <= 127:
            raise ValueError("wind speed is +-127 km/h after the +127 bias")
        wind = wind_speed_kph + FEC_WIND_SPEED_BIAS
    return bytes([
        PAGE_FEC_WIND_RESISTANCE,
        INVALID_U8, INVALID_U8, INVALID_U8, INVALID_U8,
        INVALID_U8 if coefficient_centi is None else _u8(coefficient_centi),
        _u8(wind),
        INVALID_U8 if drafting_centi is None else _u8(drafting_centi),
    ])


def decode_fec_wind_resistance(payload: bytes) -> dict:
    return {
        "page": payload[0],
        "coefficient_centi": (None if payload[5] == INVALID_U8
                              else payload[5]),
        "wind_speed_kph": (None if payload[6] == INVALID_U8
                           else payload[6] - FEC_WIND_SPEED_BIAS),
        "drafting_centi": None if payload[7] == INVALID_U8 else payload[7],
    }


def encode_fec_user_config(user_weight_10g: int | None) -> bytes:
    """Page 55 (0x37), User Configuration - the user's mass only.

    Bytes [3..7] are bicycle wheel diameter, bicycle weight and gear ratio in a
    sub-byte packing this project has not transcribed and has no use for; they
    go out as the not-supplied sentinel. radiant/include/radiant/radiant_profile_fec_tx.h
    records the same decision on the C side.
    """
    weight = INVALID_U16 if user_weight_10g is None else _u16(user_weight_10g)
    return bytes([PAGE_FEC_USER_CONFIG]) + _le16(weight) + \
        bytes([INVALID_U8, INVALID_U8, INVALID_U8, INVALID_U8, INVALID_U8])


def decode_fec_user_config(payload: bytes) -> dict:
    weight = _rd_le16(payload, 1)
    return {
        "page": payload[0],
        "user_weight_10g": None if weight == INVALID_U16 else weight,
    }


def encode_fec_request(page: int, tx_count: int = 1,
                       acknowledged: bool = False,
                       command_type: int = FEC_REQUEST_CMD_DATA_PAGE) -> bytes:
    """Page 70 (0x46), Request Data Page."""
    if not 0 <= tx_count <= 0x7F:
        raise ValueError("bit 7 of byte [5] is the acknowledged flag, so the "
                         "transmit count is 7 bits")
    return bytes([
        PAGE_FEC_REQUEST,
        INVALID_U8, INVALID_U8, INVALID_U8, INVALID_U8,
        (tx_count & 0x7F) | (0x80 if acknowledged else 0),
        _u8(page),
        _u8(command_type),
    ])


def decode_fec_request(payload: bytes) -> dict:
    return {
        "page": payload[0],
        "requested_page": payload[6],
        "tx_count": payload[5] & 0x7F,
        "acknowledged": bool(payload[5] & 0x80),
        "command_type": payload[7],
    }


_FEC_DECODERS = {
    PAGE_FEC_GENERAL: decode_fec_general,
    PAGE_FEC_SETTINGS: decode_fec_settings,
    PAGE_FEC_METABOLIC: decode_fec_metabolic,
    PAGE_FEC_TREADMILL: decode_fec_treadmill,
    PAGE_FEC_TRAINER: decode_fec_trainer,
    PAGE_FEC_BASIC_RESISTANCE: decode_fec_basic_resistance,
    PAGE_FEC_TARGET_POWER: decode_fec_target_power,
    PAGE_FEC_WIND_RESISTANCE: decode_fec_wind_resistance,
    PAGE_FEC_TRACK_RESISTANCE: decode_fec_track_resistance,
    PAGE_FEC_CAPABILITIES: decode_fec_capabilities,
    PAGE_FEC_USER_CONFIG: decode_fec_user_config,
    PAGE_FEC_REQUEST: decode_fec_request,
    PAGE_FEC_CMD_STATUS: decode_fec_cmd_status,
}


# ---------------------------------------------------------------------------
# Stride Based Speed and Distance Monitor (SDM), device type 0x7C
# ---------------------------------------------------------------------------
#
# The mirror of radiant/src/profiles/radiant_profile_sdm.c. Four things here are the
# opposite of every other profile in this file, and each produces a plausible
# number rather than an error when got wrong:
#
#   1. THE PERIOD IS 8134. Not 8070 (heart rate), not 8192 (FE-C). A receiver
#      told the wrong period never opens the channel and nothing anywhere names
#      the period as the reason.
#   2. THERE IS NO 0xFF SENTINEL FOR MEASUREMENTS. An unused measurement is
#      ZERO here and validity is out of band, in page 22's capability bits.
#      0xFF in a cadence byte is a real 255 strides/min. RESERVED bytes are the
#      opposite and are 0xFF (Rev 1.6 Tables 8, 9 and 11: page 2 bytes 1, 2, 6;
#      page 3 bytes 1, 2; page 22 bytes 2-7).
#   3. "PAGE 16" IS 0x10 AND "PAGE 22" IS 0x16 - the same two digits, and they
#      swap for anybody reading one in the other base. Both spellings are on
#      every constant.
#   4. STRIDES ARE NOT STEPS. One stride is two footfalls.

SDM_DEVICE_TYPE = 0x7C
SDM_PERIOD = 8134           # ~4.03 Hz - see trap 1
SDM_PERIODS = (SDM_PERIOD,)
SDM_RF_FREQ = 57
SDM_TRANS_TYPE = 5

PAGE_SDM_DEFAULT = 0x01       # page 1
PAGE_SDM_BASE = 0x02          # page 2
PAGE_SDM_CALORIES = 0x03      # page 3
PAGE_SDM_SUMMARY = 0x10       # page 16 DECIMAL - see trap 3
PAGE_SDM_CAPABILITIES = 0x16  # page 22 DECIMAL - see trap 3

SDM_LOC_LACES = 0
SDM_LOC_MIDSOLE = 1
SDM_LOC_OTHER = 2             # a treadmill is not on anybody's shoe
SDM_LOC_ANKLE = 3

SDM_BATTERY_NEW = 0
SDM_BATTERY_GOOD = 1
SDM_BATTERY_OK = 2
SDM_BATTERY_LOW = 3

SDM_HEALTH_OK = 0
SDM_HEALTH_ERROR = 1
SDM_HEALTH_WARNING = 2

SDM_USE_INACTIVE = 0
SDM_USE_ACTIVE = 1

SDM_CAP_TIME = 1 << 0
SDM_CAP_DISTANCE = 1 << 1
SDM_CAP_SPEED = 1 << 2
SDM_CAP_LATENCY = 1 << 3
SDM_CAP_CADENCE = 1 << 4
SDM_CAP_CALORIES = 1 << 5

# Three fractional denominators on one profile, which is the other way this
# one goes wrong by a small ratio rather than obviously.
SDM_TIME_FRAC_DEN = 200
SDM_SPEED_FRAC_DEN = 256
SDM_DIST_FRAC_DEN = 16
SDM_CAD_FRAC_DEN = 16
SDM_LATENCY_DEN = 32
SDM_SPEED_MAX_MM_S = 15996    # the integer part is a NIBBLE

# The interleave: 1, 1, X, X for 64 messages, then ONE common page twice
# consecutively (80, 80 in one cycle; 81, 81 in the next) - a 66-message
# cycle, which is not the 121 of COMMON_PAGE_INTERVAL and not the 66 of FE-C
# by coincidence either. X is page 3 in alternate groups only when page 22
# declares calories. Mirrors radiant_profile_sdm.c.
SDM_GROUP_SLOTS = 4
SDM_DATA_MESSAGES = 64
SDM_CYCLE = SDM_DATA_MESSAGES + 2


def sdm_status(location: int, battery: int, health: int,
               use_state: int) -> int:
    """Byte [7] of pages 2 and 3: four two-bit fields, each masked."""
    return (((location & 0x03) << 6) | ((battery & 0x03) << 4) |
            ((health & 0x03) << 2) | (use_state & 0x03))


def sdm_status_split(status: int) -> dict:
    return {
        "location": (status >> 6) & 0x03,
        "battery": (status >> 4) & 0x03,
        "health": (status >> 2) & 0x03,
        "use_state": status & 0x03,
    }


def sdm_speed_split(mm_s: int) -> tuple:
    """(integer m/s, 1/256 m/s) for a speed in mm/s.

    Raises above 15.996 m/s: the integer part lives in a nibble, and a wrapped
    16 m/s reads as a stopped treadmill on a receiver's screen.
    """
    if not 0 <= mm_s <= SDM_SPEED_MAX_MM_S:
        raise ValueError(f"speed {mm_s} mm/s does not fit a nibble plus a "
                         f"1/256 byte (max {SDM_SPEED_MAX_MM_S})")
    return mm_s // 1000, ((mm_s % 1000) * SDM_SPEED_FRAC_DEN) // 1000


def sdm_speed_mm_s(int_mps: int, frac_256: int) -> int:
    return (int_mps & 0x0F) * 1000 + (frac_256 * 1000) // SDM_SPEED_FRAC_DEN


def encode_sdm_default(time_frac_200: int, time_s: int, distance_m: int,
                       distance_frac_16: int, speed_int_mps: int,
                       speed_frac_256: int, strides: int,
                       latency_32: int) -> bytes:
    """Page 1 (0x01), Default Data.

    Byte [4] is TWO nibbles: distance fraction high, speed integer low. The
    stride count in byte [6] is required, not optional - it is the field that
    survives a lost packet, the way the beat count is on heart rate.
    """
    if not 0 <= distance_frac_16 <= 0x0F or not 0 <= speed_int_mps <= 0x0F:
        raise ValueError("byte [4] is two nibbles; a value that does not fit "
                         "corrupts the other field rather than itself")
    return bytes([
        PAGE_SDM_DEFAULT,
        _u8(time_frac_200), _u8(time_s), _u8(distance_m),
        (distance_frac_16 << 4) | speed_int_mps,
        _u8(speed_frac_256), _u8(strides), _u8(latency_32),
    ])


def decode_sdm_default(payload: bytes) -> dict:
    return {
        "page": payload[0],
        "time_frac_200": payload[1],
        "time_s": payload[2],
        "distance_m": payload[3],
        "distance_frac_16": (payload[4] >> 4) & 0x0F,
        "speed_int_mps": payload[4] & 0x0F,
        "speed_frac_256": payload[5],
        "strides": payload[6],
        "latency_32": payload[7],
    }


def encode_sdm_supplementary(page: int, cadence_strides_min: int,
                             cadence_frac_16: int, speed_int_mps: int,
                             speed_frac_256: int, status: int,
                             calories: int = 0) -> bytes:
    """Pages 2 (0x02) Base and 3 (0x03) Calories - one template.

    The only difference is byte [6], which carries accumulated calories on page
    3 and is reserved on page 2. Reserved is 0xFF (Tables 8 and 9); an unused
    MEASUREMENT is 0x00 - the two halves of trap 2.
    """
    if page not in (PAGE_SDM_BASE, PAGE_SDM_CALORIES):
        raise ValueError("the supplementary template is pages 2 and 3 only")
    if not 0 <= cadence_frac_16 <= 0x0F or not 0 <= speed_int_mps <= 0x0F:
        raise ValueError("byte [4] is two nibbles")
    return bytes([
        page, 0xFF, 0xFF, _u8(cadence_strides_min),
        (cadence_frac_16 << 4) | speed_int_mps,
        _u8(speed_frac_256),
        _u8(calories) if page == PAGE_SDM_CALORIES else 0xFF,
        _u8(status),
    ])


def decode_sdm_supplementary(payload: bytes) -> dict:
    return {
        "page": payload[0],
        "cadence_strides_min": payload[3],
        "cadence_frac_16": (payload[4] >> 4) & 0x0F,
        "speed_int_mps": payload[4] & 0x0F,
        "speed_frac_256": payload[5],
        "calories": payload[6] if payload[0] == PAGE_SDM_CALORIES else 0,
        "status": payload[7],
    }


def encode_sdm_summary(strides: int, distance_256: int) -> bytes:
    """Page 16 DECIMAL (0x10), Distance and Strides Summary.

    Wider than page 1's accumulators and answering a different question: these
    are session totals for displaying, page 1's are rolling counters for
    differencing.
    """
    if not 0 <= strides <= 0xFFFFFF:
        raise ValueError("the stride total is 24 bits; truncating it restarts "
                         "a session total mid-run")
    return bytes([
        PAGE_SDM_SUMMARY,
        strides & 0xFF, (strides >> 8) & 0xFF, (strides >> 16) & 0xFF,
        distance_256 & 0xFF, (distance_256 >> 8) & 0xFF,
        (distance_256 >> 16) & 0xFF, (distance_256 >> 24) & 0xFF,
    ])


def decode_sdm_summary(payload: bytes) -> dict:
    return {
        "page": payload[0],
        "strides": payload[1] | (payload[2] << 8) | (payload[3] << 16),
        "distance_256": (payload[4] | (payload[5] << 8) |
                         (payload[6] << 16) | (payload[7] << 24)),
    }


def encode_sdm_capabilities(flags: int) -> bytes:
    """Page 22 DECIMAL (0x16), Capabilities.

    Required on request in Rev 1.6, and it IS this profile's validity
    convention: a sensor that never answers it is a sensor whose zeros a
    receiver cannot tell from readings.
    """
    # Bytes 2-7: Table 11, "Set all bytes to 0xFF".
    return bytes([PAGE_SDM_CAPABILITIES, _u8(flags),
                  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF])


def decode_sdm_capabilities(payload: bytes) -> dict:
    return {"page": payload[0], "flags": payload[1]}


_SDM_DECODERS = {
    PAGE_SDM_DEFAULT: decode_sdm_default,
    PAGE_SDM_BASE: decode_sdm_supplementary,
    PAGE_SDM_CALORIES: decode_sdm_supplementary,
    PAGE_SDM_SUMMARY: decode_sdm_summary,
    PAGE_SDM_CAPABILITIES: decode_sdm_capabilities,
}

# The pages an SDM master serves on request (radiant_profile_sdm_request()).
SDM_REQUESTABLE = (PAGE_SDM_SUMMARY, PAGE_SDM_CAPABILITIES,
                   PAGE_COMMON_MANUFACTURER, PAGE_COMMON_PRODUCT)
# Page 70 byte 5 = 0x80, "until acknowledged": this master's cap, as
# RADIANT_PROFILE_SDM_REQUEST_UNTIL_ACK_MAX.
SDM_REQUEST_UNTIL_ACK_MAX = 16


class SdmMaster:
    """Mirror of radiant_profile_sdm_next(): which page an SDM sends next.

    caps is page 22's flags byte; it also decides whether page 3 is in the
    rotation (Table 9: no calorie figure, no page 3). common is
    {0x50: payload, 0x51: payload}. next(encode) asks encode(page) for the
    bytes of pages 1, 2, 3, 16 and 22.

    After next(), reply_acked says whether that page is an acknowledged reply
    to page 70; the caller sends it as acknowledged data and reports the
    transfer's end with reply_result(). Same cases as test_profile_sdm.c.
    """

    def __init__(self, caps: int, common: dict):
        self.caps = caps
        self.common = common
        self.messages = 0
        self.group_slot = 0
        self.group_is_calories = False
        self.req_page = 0
        self.req_left = 0
        self.req_in_group = False
        self.req_acked = False
        self.req_until_ack = False
        self.reply_acked = False

    def request(self, page: int, count: int) -> bool:
        """radiant_profile_sdm_request(): broadcast copies. False = refused."""
        if page not in SDM_REQUESTABLE:
            return False
        self.req_page = page
        self.req_left = count or 1
        self.req_acked = False
        self.req_until_ack = False
        self.reply_acked = False
        self.req_in_group = False
        return True

    def rx(self, payload: bytes) -> bool:
        """radiant_profile_sdm_handle_request(). True if a reply was scheduled."""
        if len(payload) < 8 or payload[0] != PAGE_COMMON_REQUEST:
            return False
        if payload[7] != 0x01:
            return False
        acked = bool(payload[5] & 0x80)
        count = payload[5] & 0x7F
        until_ack = count == 0
        if until_ack:
            if not acked:
                return False
            count = SDM_REQUEST_UNTIL_ACK_MAX
        if not self.request(payload[6], count):
            return False
        self.req_acked = acked
        self.req_until_ack = until_ack
        return True

    def reply_result(self, acknowledged: bool) -> None:
        if not self.reply_acked:
            return
        self.reply_acked = False
        if acknowledged and self.req_until_ack:
            self.req_left = 0

    def _page(self, page: int, encode) -> bytes:
        if page in self.common:
            return self.common[page]
        return encode(page)

    def next(self, encode) -> bytes:
        self.reply_acked = False
        pos = self.messages % SDM_CYCLE
        if pos >= SDM_DATA_MESSAGES:
            even = (self.messages // SDM_CYCLE) % 2 == 0
            payload = self.common[PAGE_COMMON_MANUFACTURER if even
                                  else PAGE_COMMON_PRODUCT]
        else:
            if self.group_slot == 2:
                self.req_in_group = self.req_left != 0
            if self.group_slot >= 2 and self.req_in_group and self.req_left:
                payload = self._page(self.req_page, encode)
                self.req_left -= 1
                self.reply_acked = self.req_acked
            elif self.group_slot < 2:
                payload = encode(PAGE_SDM_DEFAULT)
            else:
                payload = encode(
                    PAGE_SDM_CALORIES
                    if self.group_is_calories and self.caps & SDM_CAP_CALORIES
                    else PAGE_SDM_BASE)

        self.messages += 1
        self.group_slot += 1
        if self.group_slot >= SDM_GROUP_SLOTS:
            self.group_slot = 0
            self.group_is_calories = not self.group_is_calories
        if self.messages % SDM_CYCLE == 0:
            self.group_slot = 0
        return payload


# ---------------------------------------------------------------------------
# Common pages
# ---------------------------------------------------------------------------


def encode_common_80(hw_revision: int, manufacturer_id: int,
                     model_number: int) -> bytes:
    """Page 80, Manufacturer's Information.

        [0]    page 0x50
        [1..2] reserved, 0xFF
        [3]    hardware revision
        [4..5] manufacturer id (LE)
        [6..7] model number (LE)
    """
    return (bytes([PAGE_COMMON_MANUFACTURER, INVALID_U8, INVALID_U8,
                   _u8(hw_revision)])
            + _le16(manufacturer_id) + _le16(model_number))


def decode_common_80(payload: bytes) -> dict:
    return {
        "page": payload[0],
        "hw_revision": payload[3],
        "manufacturer_id": _rd_le16(payload, 4),
        "model_number": _rd_le16(payload, 6),
    }


def encode_common_81(sw_revision_main: int, serial_number: int | None,
                     sw_revision_supplemental: int | None = None) -> bytes:
    """Page 81, Product Information.

        [0]    page 0x51
        [1]    reserved, 0xFF
        [2]    supplemental software revision, 0xFF when not used
        [3]    main software revision
        [4..7] serial number (LE, 32-bit), 0xFFFFFFFF when not supplied

    `serial_number=None` emits the not-supplied sentinel - the whole of the
    page 81 privacy rule. A 32-bit serial broadcast in the clear is unaffected
    by device-number re-rolling and defeats identity Tiers 1 and 2 outright;
    see docs/radiant-security.md section 5.4.
    """
    supplemental = (INVALID_U8 if sw_revision_supplemental is None
                    else _u8(sw_revision_supplemental))
    serial = (INVALID_U32 if serial_number is None
              else serial_number & 0xFFFFFFFF)
    return bytes([
        PAGE_COMMON_PRODUCT,
        INVALID_U8,
        supplemental,
        _u8(sw_revision_main),
        serial & 0xFF,
        (serial >> 8) & 0xFF,
        (serial >> 16) & 0xFF,
        (serial >> 24) & 0xFF,
    ])


def decode_common_81(payload: bytes) -> dict:
    """The mirror of encode_common_81. Returns None, not the raw 0xFFFFFFFF,
    for the not-supplied sentinel - the raw value would look like a real,
    shared serial number to every caller.
    """
    serial = int.from_bytes(payload[4:8], "little")
    return {
        "page": payload[0],
        "sw_revision_supplemental": (None if payload[2] == INVALID_U8
                                     else payload[2]),
        "sw_revision_main": payload[3],
        "serial_number": None if serial == INVALID_U32 else serial,
    }


def battery_identifier(count: int = 0, index: int = 0) -> int:
    """Page 82 byte 2 (Common Data Pages 6.11.1, Table 6-13): number of
    batteries in bits 3..0, this battery's identifier in bits 7..4, 0xFF when
    not used (count 0, the single-battery case). Mirrors
    radiant_profile_common_82()."""
    if not 0 <= count <= 15 or not 0 <= index <= 15:
        raise ValueError("battery count and identifier are nibbles")
    return INVALID_U8 if count == 0 else (count | (index << 4))


def encode_common_82(fractional_voltage: int, coarse_voltage: int,
                     status: int, operating_time: int = 0,
                     time_resolution_16s: bool = False,
                     battery_id: int = INVALID_U8) -> bytes:
    """Page 82, Battery Status. Emitted by aerosense's declared TX API.

        [0]    page 0x52
        [1]    reserved, 0xFF
        [2]    battery identifier: the raw byte, battery_identifier() packs
               it (count in bits 3..0, id in bits 7..4, 0xFF = not used)
        [3..5] cumulative operating time (LE, 24-bit)
        [6]    fractional battery voltage, 1/256 V
        [7]    coarse voltage (low nibble) and status (bits 4..6), bit 7 is
               the time resolution: 0 = 16 s units, 1 = 2 s units
    """
    operating_time &= 0xFFFFFF
    descriptor = (_u8(coarse_voltage) & 0x0F) | ((status & 0x07) << 4)
    if not time_resolution_16s:
        descriptor |= 0x80
    return bytes([
        PAGE_COMMON_BATTERY,
        INVALID_U8,
        _u8(battery_id),
        operating_time & 0xFF,
        (operating_time >> 8) & 0xFF,
        (operating_time >> 16) & 0xFF,
        _u8(fractional_voltage),
        descriptor,
    ])


def decode_common_82(payload: bytes) -> dict:
    return {
        "page": payload[0],
        "battery_id": payload[2],
        # Table 6-13's nibbles; None when the field is not used (0xFF).
        "battery_count": None if payload[2] == INVALID_U8 else payload[2] & 0x0F,
        "battery_index": None if payload[2] == INVALID_U8 else payload[2] >> 4,
        "operating_time": int.from_bytes(payload[3:6], "little"),
        "fractional_voltage": payload[6],
        "coarse_voltage": payload[7] & 0x0F,
        "status": (payload[7] >> 4) & 0x07,
        "time_resolution_16s": not (payload[7] & 0x80),
        "voltage": (payload[7] & 0x0F) + payload[6] / 256.0,
    }


# Page 84's subpage catalogue, Table 6-17. Names, not descriptions: the table
# transposes the descriptions of 7 and 8 (7 is NAMED the minimum and DESCRIBED
# as "the maximum recorded temperature", 8 the mirror image) and the names are
# the self-consistent half. Same call, and same register, as
# radiant/include/radiant/radiant_profile_common.h's defect note and
# docs/device-profiles.md section 3.14's note on Controls page 0x49.
SUBPAGE_TEMPERATURE = 1
SUBPAGE_PRESSURE = 2
SUBPAGE_HUMIDITY = 3
SUBPAGE_WIND_SPEED = 4
SUBPAGE_WIND_DIRECTION = 5
SUBPAGE_CHARGE_CYCLES = 6
SUBPAGE_TEMP_MIN = 7
SUBPAGE_TEMP_MAX = 8
SUBPAGE_INVALID = 0xFF

_SUBPAGE_NAMES = {
    SUBPAGE_TEMPERATURE: "temperature",
    SUBPAGE_PRESSURE: "pressure",
    SUBPAGE_HUMIDITY: "humidity",
    SUBPAGE_WIND_SPEED: "wind_speed",
    SUBPAGE_WIND_DIRECTION: "wind_direction",
    SUBPAGE_CHARGE_CYCLES: "charge_cycles",
    SUBPAGE_TEMP_MIN: "temp_min",
    SUBPAGE_TEMP_MAX: "temp_max",
}

# The subpages whose wire field is two's complement. Everything else in
# Table 6-17 is unsigned, and getting this backwards turns -5.00 degC into
# +650.31 degC without any value looking obviously wrong.
_SUBPAGE_SIGNED = frozenset(
    (SUBPAGE_TEMPERATURE, SUBPAGE_TEMP_MIN, SUBPAGE_TEMP_MAX))


def decode_common_84(payload: bytes) -> dict:
    """Page 84, Subfield Data. Decode only - nothing here transmits it.

        [0]    page 0x54
        [1]    reserved, 0xFF
        [2]    subpage 1 - the page value for bytes 4 & 5; 1-254, 0xFF invalid
        [3]    subpage 2 - the page value for bytes 6 & 7; 1-254, 0xFF invalid
        [4..5] data field 1 (LE, 16-bit), per subpage 1
        [6..7] data field 2 (LE, 16-bit), per subpage 2

    The C mirror is radiant/src/profiles/radiant_profile_common.c's
    radiant_profile_common_decode_84(); the vocabulary-side conversions are
    radiant/src/bridge/radiant_common_adapter.c.
    Returns a two-element `slots` list, in wire order. Each slot is a dict of
    `subpage`, `name` (None for a reserved or invalid subpage), `raw` (the
    little-endian u16 as it arrived) and `value` - the raw scaled into the
    subpage's own stated unit, or None when the subpage is one this decoder
    does not know.

    A reserved subpage (9-254) or the 0xFF invalid sentinel is a NORMAL answer,
    not an error - the other slot may still carry something useful - so the
    slot comes back with `name` and `value` of None rather than raising.

    The encoder, encode_common_84(), exists for one bench use: ant_sim.py's
    --page84 puts single page-84 frames on a simulated strap's channel to test
    the Matter plane's confirm-before-create gate.
    """
    slots = []
    for subpage, offset in ((payload[2], 4), (payload[3], 6)):
        raw = _rd_le16(payload, offset)
        name = _SUBPAGE_NAMES.get(subpage)
        if subpage in _SUBPAGE_SIGNED:
            signed = raw - 0x10000 if raw & 0x8000 else raw
            value = signed / 100.0          # 0.01 degC
        elif subpage == SUBPAGE_PRESSURE:
            value = raw / 100.0             # 0.01 kPa
        elif subpage == SUBPAGE_HUMIDITY:
            value = raw / 100.0             # 0.01 %
        elif subpage == SUBPAGE_WIND_SPEED:
            value = raw / 100.0             # 0.01 km/h
        elif subpage == SUBPAGE_WIND_DIRECTION:
            value = raw * 0.05              # 0.05 deg
        elif subpage == SUBPAGE_CHARGE_CYCLES:
            value = raw                     # cycles, a cumulative count
        else:
            value = None
        slots.append({
            "subpage": subpage,
            "name": name,
            "raw": raw,
            "value": value,
        })

    return {
        "page": payload[0],
        "slots": slots,
    }


def encode_common_84(slot0: tuple[int, float] | None,
                     slot1: tuple[int, float] | None) -> bytes:
    """Page 84, Subfield Data - the inverse of decode_common_84().

    Each slot is `(subpage, value)` with `value` in the subpage's own unit, as
    decode_common_84() returns it (degC, kPa, %, km/h, degrees, cycles), or
    None for an unused slot (subpage 0xFF, data 0xFFFF). Only the subpages
    decode_common_84() scales are accepted; a value that does not fit the
    16-bit field raises rather than wrapping into a plausible wrong reading.

    Bench use only (ant_sim.py --page84): nothing in this project is a weather
    station.
    """
    out = bytearray([PAGE_COMMON_SUBFIELD, INVALID_U8, SUBPAGE_INVALID,
                     SUBPAGE_INVALID, 0xFF, 0xFF, 0xFF, 0xFF])
    for index, slot in enumerate((slot0, slot1)):
        if slot is None:
            continue
        subpage, value = slot
        if subpage in _SUBPAGE_SIGNED:
            raw = int(round(value * 100.0))
            lo, hi = -0x8000, 0x7FFF
        elif subpage in (SUBPAGE_PRESSURE, SUBPAGE_HUMIDITY,
                         SUBPAGE_WIND_SPEED):
            raw = int(round(value * 100.0))
            lo, hi = 0, 0xFFFF
        elif subpage == SUBPAGE_WIND_DIRECTION:
            raw = int(round(value / 0.05))
            lo, hi = 0, 0xFFFF
        elif subpage == SUBPAGE_CHARGE_CYCLES:
            raw = int(value)
            lo, hi = 0, 0xFFFF
        else:
            raise ValueError(f"page 84 subpage {subpage} has no encoder")
        if not lo <= raw <= hi:
            raise ValueError(f"page 84 subpage {subpage}: {value} does not "
                             f"fit the 16-bit field")
        out[2 + index] = subpage
        out[4 + 2 * index:6 + 2 * index] = (raw & 0xFFFF).to_bytes(2, "little")
    return bytes(out)


# ---------------------------------------------------------------------------
# RadiANT compat pages, on an ANT+ device type
#
# docs/radiant-security-compat.md section 11 is normative;
# docs/decisions.md#adr-0008 pins the
# bytes. Pages are ADDED to an ANT+ profile - a legacy receiver just skips a
# page number it doesn't know.
#
# Framing lives here; cryptography does not. Every function below takes/
# returns tag bytes only - tools/radiant_crypto.py computes them, mirrored by
# radiant/src/radiant_sec_compat.c. This module imports nothing from
# either.
#
# Two page numbers are allocated; 0x79 gets neither, permanently - it has no
# page-number byte, so an inserted page would decode as speed and cadence.
# ---------------------------------------------------------------------------

COMPAT_VERSION = 1

# The allocation, registered in docs/profile-registry.md.
#
# 0x70 IS THE BEACON AND ALSO THE NIBBLE BASE OF THE ATTESTATION CLAIM. Byte
# [0] of an attestation page is `COMPAT_PAGE_BASE | subtype`, which is the same
# nibble that goes into the MAC'd nonce at position 9 - so the page byte is
# DERIVED from the subtype rather than being a second, independent statement.
#
# Subtype 0x03, the SWITCH/RETURN announcement, would be page 0x73 by that
# rule and deliberately never appears on air: it rides frames 2 and 3 of the
# beacon page's own frame set instead, rejected on the 7-bit namespace alone.
COMPAT_PAGE_BASE = 0x70
COMPAT_PAGE_BEACON = 0x70
COMPAT_PAGE_ATTEST_TIER_I = 0x71
COMPAT_PAGE_ATTEST_TIER_II = 0x72
COMPAT_PAGE_MAX = 0x7F

# Every page number the compat layer puts on the air. A receiver interleaves
# them the way it interleaves common pages 80 and 81 - not data pages, and
# each displaces one, a distinction any per-message counter must be told.
COMPAT_PAGES = (COMPAT_PAGE_BEACON, COMPAT_PAGE_ATTEST_TIER_I,
                COMPAT_PAGE_ATTEST_TIER_II)

# The device types this project puts compat pages on. Speed and cadence is
# absent by construction rather than by omission.
COMPAT_DEVICE_TYPES = (BPWR_DEVICE_TYPE, HRM_DEVICE_TYPE)

# Mirrors of tools/radiant_crypto.py, which mirrors radiant_sec_compat.h.
# scripts/check_profile_registry.py checks all three agree - a page/nonce
# subtype mismatch would produce a tag that verifies nowhere.
COMPAT_DOM = 0x04
COMPAT_SUBTYPE_TIER_I = 0x01
COMPAT_SUBTYPE_TIER_II = 0x02
COMPAT_SUBTYPE_ANNOUNCE = 0x03
COMPAT_TIER_I_TAG_BITS = 40
COMPAT_TIER_II_TAG_BITS = 48
COMPAT_TIER_I_TAG_BYTES = COMPAT_TIER_I_TAG_BITS // 8
COMPAT_TIER_II_TAG_BYTES = COMPAT_TIER_II_TAG_BITS // 8
COMPAT_WINDOW_SIZES = (4, 8, 16, 32)
COMPAT_COUNTDOWN_LENGTHS = (16, 32, 64, 128)
COMPAT_DEFAULT_WINDOW = 8
COMPAT_DEFAULT_COUNTDOWN = 64

# Tier I's interval is in SECONDS and decoupled from the data rate. That is the
# whole compatibility argument: at 4 Hz, 20 s is one page in ~81 - 1.2% of
# slots, below the 1.65% ANT+ itself spends on common pages 80 and 81.
COMPAT_DEFAULT_TIER_I_INTERVAL_S = 20.0

# During a countdown the beacon is promoted from its ordinary 1-in-121 slot to
# 1 in 8, and the countdown field counts those promoted intervals rather than
# messages - which is what lets six bits reach a 128-message countdown.
COMPAT_BEACON_PROMOTED_INTERVAL = 8
COMPAT_COUNTDOWN_MAX = 0x3F

COMPAT_POLICY_NEVER = 0
COMPAT_POLICY_PHYSICAL = 1
COMPAT_POLICY_COMMAND = 2
COMPAT_POLICY_ALWAYS = 3
COMPAT_POLICIES = (COMPAT_POLICY_NEVER, COMPAT_POLICY_PHYSICAL,
                   COMPAT_POLICY_COMMAND, COMPAT_POLICY_ALWAYS)

COMPAT_CAP_ATTEST_AVAILABLE = 0x01
COMPAT_CAP_PRIVATE_AVAILABLE = 0x02
COMPAT_CAP_PAIRING_OPEN = 0x04
COMPAT_CAP_PAIRING_AVAILABLE = 0x08

COMPAT_MODE_FIXED = 0
COMPAT_MODE_OPPORTUNISTIC = 1

COMPAT_REASON_COMMAND = 0
COMPAT_REASON_PHYSICAL = 1
COMPAT_REASON_TIMEOUT_REVERT = 2
COMPAT_REASON_RESERVED = 3

# Frame indices in the beacon page's set. The set is two frames in the steady
# state and four during a countdown, and byte [1] carries
# (index << 4) | (count - 1) - so frames 0 and 1 are 0x01/0x11 normally and
# 0x03/0x13 while the announcement is running. The count is in every frame so
# a receiver hearing only frame 2 still knows how many to wait for.
COMPAT_FRAME_BEACON_0 = 0
COMPAT_FRAME_BEACON_1 = 1
COMPAT_FRAME_ANNOUNCE_A = 2
COMPAT_FRAME_ANNOUNCE_B = 3
COMPAT_BEACON_FRAMES = 2
COMPAT_BEACON_FRAMES_ANNOUNCING = 4

COMPAT_HINT_BYTES = 3


def compat_window_code(window: int) -> int:
    """The 2-bit code for an attestation window N."""
    if window not in COMPAT_WINDOW_SIZES:
        raise ValueError(f"N must be one of {COMPAT_WINDOW_SIZES}, got {window}")
    return COMPAT_WINDOW_SIZES.index(window)


def compat_window_for_code(code: int) -> int:
    """N, from the 2-bit code the beacon carries."""
    if not 0 <= code <= 3:
        raise ValueError(f"the window code is 2 bits, got {code}")
    return COMPAT_WINDOW_SIZES[code]


def compat_attest_page(subtype: int) -> int:
    """The page byte an attestation subtype rides on.

    One expression, used by the encoder and the decoder both, so the page and
    the nonce can never disagree about which tier a tag belongs to.
    """
    if not 1 <= subtype <= 0x0F:
        raise ValueError(f"the subtype is a nibble in 1..15, got {subtype}")
    return COMPAT_PAGE_BASE | subtype


def _compat_head(page: int, index: int, count: int, toggle: bool) -> bytes:
    """Bytes [0] and [1] of a compat frame."""
    if page > COMPAT_PAGE_MAX:
        raise ValueError(f"compat page 0x{page:02X} is above 0x7F; heart rate's "
                         "byte 0 carries a page-change toggle in bit 7")
    if not 1 <= count <= 16:
        raise ValueError(f"a frame set is 1..16 frames, got {count}")
    if not 0 <= index < count:
        raise ValueError(f"frame index {index} is not inside a {count}-frame set")
    return bytes([page | (HR_PAGE_TOGGLE if toggle else 0),
                  (index << 4) | (count - 1)])


def compat_frame_index(payload: bytes) -> tuple:
    """(index, count) out of byte [1]'s two halves."""
    return (payload[1] >> 4) & 0x0F, (payload[1] & 0x0F) + 1


@dataclasses.dataclass
class CompatBeacon:
    """Layer A, the capability beacon. Two frames under page 0x70.

    No epoch field, deliberately: for a hostless node the epoch is the boot
    counter, and broadcasting it would fingerprint the device. A receiver
    recovers it by searching forward against the key-group hint instead.
    """

    version: int = COMPAT_VERSION
    attest_available: bool = True
    private_available: bool = False
    pairing_open: bool = False
    pairing_available: bool = False
    policy: int = COMPAT_POLICY_NEVER
    window: int = COMPAT_DEFAULT_WINDOW
    mode: int = COMPAT_MODE_FIXED
    pending_switch: bool = False
    key_group_hint: bytes = b"\x00\x00\x00"
    target_device_type: int = 0
    target_device_number: int = 0
    target_period: int = 0


def _compat_beacon_validate(b: CompatBeacon) -> None:
    if b.version != COMPAT_VERSION:
        raise ValueError(f"compat envelope version {b.version} is not v1")
    if b.policy not in COMPAT_POLICIES:
        raise ValueError(f"private policy {b.policy} is not 0..3")
    if b.mode == COMPAT_MODE_OPPORTUNISTIC:
        raise ValueError("opportunistic attestation is specified and "
                         "deliberately not implemented in v1")
    if len(b.key_group_hint) != COMPAT_HINT_BYTES:
        raise ValueError(f"the key-group hint is {COMPAT_HINT_BYTES} bytes, "
                         f"got {len(b.key_group_hint)}")
    # A node advertising "private-available" with policy `never` says it will
    # do something it decided never to do - a receiver can't tell which half
    # to trust.
    if b.private_available != (b.policy != COMPAT_POLICY_NEVER):
        raise ValueError("private-available and private policy disagree: "
                         f"available={b.private_available}, policy={b.policy}")
    if b.target_device_type > HR_PAGE_NUMBER_MASK:
        raise ValueError("a device type is 7 bits; bit 7 is the pairing bit")
    # Zero on a `never` node - there is nowhere for it to go - and zero on any
    # node with announce = silent, whatever its policy.
    if b.policy == COMPAT_POLICY_NEVER and (b.target_device_type
                                            or b.target_device_number
                                            or b.target_period):
        raise ValueError("a `never` node has no private-mode locator to carry")
    compat_window_code(b.window)


def encode_compat_beacon(b: CompatBeacon,
                         frame_count: int = COMPAT_BEACON_FRAMES,
                         toggle: bool = False) -> list:
    """The beacon's two frames.

        frame 0   [1] = (0 << 4) | (count - 1)
          [2]     bits 7:4 version, bit 3 pairing-available, bit 2 pairing-open,
                  bit 1 private-available, bit 0 attest-available
          [3]     bits 1:0 policy, bits 3:2 window N, bit 4 mode,
                  bit 5 pending switch, bits 7:6 reserved
          [4..6]  key-group hint, trunc24( CMAC(K_id, epoch) )
          [7]     reserved, must be 0

        frame 1   [1] = (1 << 4) | (count - 1)
          [2]     private-mode target device type (bits 6:0)
          [3..4]  private-mode target device number, LE
          [5..6]  private-mode target channel period, LE
          [7]     reserved, must be 0

    `frame_count` is 2 in the steady state and 4 while a countdown is running,
    because the announcement frames join THIS set rather than getting a page
    number of their own.
    """
    _compat_beacon_validate(b)
    return [
        _compat_head(COMPAT_PAGE_BEACON, COMPAT_FRAME_BEACON_0, frame_count,
                     toggle) + bytes([
                         (b.version << 4)
                         | (COMPAT_CAP_PAIRING_AVAILABLE if b.pairing_available else 0)
                         | (COMPAT_CAP_PAIRING_OPEN if b.pairing_open else 0)
                         | (COMPAT_CAP_PRIVATE_AVAILABLE if b.private_available else 0)
                         | (COMPAT_CAP_ATTEST_AVAILABLE if b.attest_available else 0),
                         b.policy
                         | (compat_window_code(b.window) << 2)
                         | (b.mode << 4)
                         | (0x20 if b.pending_switch else 0),
                     ]) + bytes(b.key_group_hint) + bytes(1),
        _compat_head(COMPAT_PAGE_BEACON, COMPAT_FRAME_BEACON_1, frame_count,
                     toggle) + bytes([b.target_device_type])
        + _le16(b.target_device_number) + _le16(b.target_period) + bytes(1),
    ]


def decode_compat_beacon(frames) -> CompatBeacon:
    """Both frames back into a beacon. Malformed is an error, not a guess."""
    frames = [bytes(f[:8]) for f in frames]
    if len(frames) != COMPAT_BEACON_FRAMES:
        raise ValueError(f"a beacon is {COMPAT_BEACON_FRAMES} frames, got "
                         f"{len(frames)}")
    for index, frame in enumerate(frames):
        if frame[0] & HR_PAGE_NUMBER_MASK != COMPAT_PAGE_BEACON:
            raise ValueError(f"frame {index} is page "
                             f"0x{frame[0] & HR_PAGE_NUMBER_MASK:02X}, not the "
                             f"beacon page 0x{COMPAT_PAGE_BEACON:02X}")
        if compat_frame_index(frame)[0] != index:
            raise ValueError(f"frame {index} carries frame index "
                             f"{compat_frame_index(frame)[0]}")
        if frame[7] != 0:
            raise ValueError(f"frame {index} byte [7] is reserved and must be 0")
    if frames[0][3] & 0xC0:
        raise ValueError("byte [3] bits 7:6 are reserved and must be 0")

    b = CompatBeacon(
        version=(frames[0][2] >> 4) & 0x0F,
        pairing_available=bool(frames[0][2] & COMPAT_CAP_PAIRING_AVAILABLE),
        pairing_open=bool(frames[0][2] & COMPAT_CAP_PAIRING_OPEN),
        private_available=bool(frames[0][2] & COMPAT_CAP_PRIVATE_AVAILABLE),
        attest_available=bool(frames[0][2] & COMPAT_CAP_ATTEST_AVAILABLE),
        policy=frames[0][3] & 0x03,
        window=compat_window_for_code((frames[0][3] >> 2) & 0x03),
        mode=(frames[0][3] >> 4) & 0x01,
        pending_switch=bool(frames[0][3] & 0x20),
        key_group_hint=frames[0][4:7],
        target_device_type=frames[1][2] & HR_PAGE_NUMBER_MASK,
        target_device_number=_rd_le16(frames[1], 3),
        target_period=_rd_le16(frames[1], 5),
    )
    if frames[1][2] & HR_PAGE_TOGGLE:
        raise ValueError("the target device type is 7 bits; bit 7 must be 0")
    _compat_beacon_validate(b)
    return b


def decode_compat_beacon_frame(payload: bytes) -> dict:
    """One beacon frame, without waiting for the other.

    A frame set arrives one frame per 121 messages, so a receiver that could
    only report a complete pair would say nothing for a minute. This says what
    the frame in hand carries and names which one it is.
    """
    index, count = compat_frame_index(payload)
    result = {
        "page": payload[0] & HR_PAGE_NUMBER_MASK,
        "toggle": bool(payload[0] & HR_PAGE_TOGGLE),
        "frame_index": index,
        "frame_count": count,
    }
    if index == COMPAT_FRAME_BEACON_0:
        result.update({
            "kind": "beacon",
            "version": (payload[2] >> 4) & 0x0F,
            "attest_available": bool(payload[2] & COMPAT_CAP_ATTEST_AVAILABLE),
            "private_available": bool(payload[2] & COMPAT_CAP_PRIVATE_AVAILABLE),
            "pairing_open": bool(payload[2] & COMPAT_CAP_PAIRING_OPEN),
            "pairing_available": bool(payload[2] & COMPAT_CAP_PAIRING_AVAILABLE),
            "policy": payload[3] & 0x03,
            "window": compat_window_for_code((payload[3] >> 2) & 0x03),
            "mode": (payload[3] >> 4) & 0x01,
            "pending_switch": bool(payload[3] & 0x20),
            "key_group_hint": bytes(payload[4:7]),
        })
    elif index == COMPAT_FRAME_BEACON_1:
        result.update({
            "kind": "beacon",
            "target_device_type": payload[2] & HR_PAGE_NUMBER_MASK,
            "target_device_number": _rd_le16(payload, 3),
            "target_period": _rd_le16(payload, 5),
        })
    elif index == COMPAT_FRAME_ANNOUNCE_A:
        result.update(decode_compat_announce_a(payload))
    elif index == COMPAT_FRAME_ANNOUNCE_B:
        result.update(decode_compat_announce_b(payload))
    else:
        result["kind"] = "unknown"
        result["raw"] = bytes(payload)
    return result


@dataclasses.dataclass
class CompatAnnounce:
    """Layer C's SWITCH/RETURN frame A. Frames 2 and 3 of the beacon page's set.

    RECEIVERS ACT ON COUNTDOWN EXPIRY, NOT ON RECEIPT, which is what makes a
    handover look like a handover rather than N independent dropouts: a receiver
    joining halfway through reads the remaining count out of the frame and
    retunes on the same message as everybody else.
    """

    target_device_type: int
    target_device_number: int
    target_period: int
    reason: int = COMPAT_REASON_COMMAND
    countdown: int = 0


def encode_compat_announce_a(
        a: CompatAnnounce,
        frame_count: int = COMPAT_BEACON_FRAMES_ANNOUNCING,
        toggle: bool = False) -> bytes:
    """SWITCH/RETURN frame A: the locator, the reason and the countdown.

        [2]     target device type (bits 6:0); bit 7 must be 0
        [3..4]  target device number, LE
        [5..6]  target channel period, LE
        [7]     bits 7:6 reason, bits 5:0 countdown in promoted beacon intervals

    The countdown counts intervals of COMPAT_BEACON_PROMOTED_INTERVAL
    transmitted messages rather than messages, which is what lets six bits
    express the longest legal countdown, K = 128.
    """
    if a.target_device_type > HR_PAGE_NUMBER_MASK:
        raise ValueError("a device type is 7 bits; bit 7 is the pairing bit")
    if not 0 <= a.reason <= 3:
        raise ValueError(f"the reason is 2 bits, got {a.reason}")
    if a.reason == COMPAT_REASON_RESERVED:
        raise ValueError("reason 3 is reserved")
    if not 0 <= a.countdown <= COMPAT_COUNTDOWN_MAX:
        raise ValueError(f"the countdown is 6 bits of promoted beacon "
                         f"intervals, got {a.countdown}")
    return (_compat_head(COMPAT_PAGE_BEACON, COMPAT_FRAME_ANNOUNCE_A,
                         frame_count, toggle)
            + bytes([a.target_device_type]) + _le16(a.target_device_number)
            + _le16(a.target_period)
            + bytes([(a.reason << 6) | a.countdown]))


def decode_compat_announce_a(payload: bytes) -> dict:
    if payload[2] & HR_PAGE_TOGGLE:
        raise ValueError("the target device type is 7 bits; bit 7 must be 0")
    return {
        "kind": "announce",
        "announce": CompatAnnounce(
            target_device_type=payload[2] & HR_PAGE_NUMBER_MASK,
            target_device_number=_rd_le16(payload, 3),
            target_period=_rd_le16(payload, 5),
            reason=(payload[7] >> 6) & 0x03,
            countdown=payload[7] & COMPAT_COUNTDOWN_MAX,
        ),
        "countdown_messages": ((payload[7] & COMPAT_COUNTDOWN_MAX)
                               * COMPAT_BEACON_PROMOTED_INTERVAL),
    }


def encode_compat_announce_b(
        tag: bytes,
        frame_count: int = COMPAT_BEACON_FRAMES_ANNOUNCING,
        toggle: bool = False) -> bytes:
    """SWITCH/RETURN frame B: the tag over frame A, and nothing else.

        [2..7]  trunc48( CMAC(K_auth, nonce_block || frame_A) ), sub = 0x03

    The announcement carries its own tag rather than leaning on either
    attestation tier, and that is not belt-and-braces: Tier I covers no payload
    and Tier II is off by default, so without this frame the announcement would
    be an unauthenticated "everybody follow me to channel X" - a one-packet
    herding attack strictly worse than the mute attack this design refuses. A
    receiver acts on SWITCH only once this tag verifies.
    """
    if len(tag) != COMPAT_TIER_II_TAG_BYTES:
        raise ValueError(f"the announcement tag is {COMPAT_TIER_II_TAG_BYTES} "
                         f"bytes, got {len(tag)}")
    return (_compat_head(COMPAT_PAGE_BEACON, COMPAT_FRAME_ANNOUNCE_B,
                         frame_count, toggle) + bytes(tag))


def decode_compat_announce_b(payload: bytes) -> dict:
    return {"kind": "announce", "tag": bytes(payload[2:8])}


def encode_compat_attest_tier1(att_counter: int, tag: bytes,
                               toggle: bool = False) -> bytes:
    """Tier I, identity attestation. Page 0x71. Default on.

        [0]    COMPAT_PAGE_BASE | 0x01
        [1..2] attestation counter, low 16 bits, LE
        [3..7] trunc40( CMAC(K_auth, nonce_block) )

    IT COVERS NO PAYLOAD, AND THAT IS THE POINT. Because nothing outside this
    page is in the tag, it is verifiable on receipt and a packet lost anywhere
    else costs nothing: verification rate equals page delivery rate,
    independently of how often the page is sent - a property no window CMAC
    can have at any length.
    """
    if len(tag) != COMPAT_TIER_I_TAG_BYTES:
        raise ValueError(f"a Tier I tag is {COMPAT_TIER_I_TAG_BYTES} bytes, "
                         f"got {len(tag)}")
    page = compat_attest_page(COMPAT_SUBTYPE_TIER_I)
    return (bytes([page | (HR_PAGE_TOGGLE if toggle else 0)])
            + _le16(att_counter) + bytes(tag))


def decode_compat_attest_tier1(payload: bytes) -> dict:
    return {
        "page": payload[0] & HR_PAGE_NUMBER_MASK,
        "toggle": bool(payload[0] & HR_PAGE_TOGGLE),
        "kind": "attestation",
        "subtype": (payload[0] & HR_PAGE_NUMBER_MASK) & 0x0F,
        "att_counter": _rd_le16(payload, 1),
        "tag": bytes(payload[3:8]),
    }


def encode_compat_attest_tier2(window_index: int, tag: bytes,
                               toggle: bool = False) -> bytes:
    """Tier II, data attestation. Page 0x72. Default off.

        [0]    COMPAT_PAGE_BASE | 0x02
        [1]    window index, low 8 bits
        [2..7] trunc48( CMAC(K_auth, nonce_block || p_1 .. p_{N-1}) )

    The honest regression, and the reason this tier is off by default: a window
    CMAC is not self-synchronising under loss, so one lost packet in the window
    makes the whole window unverifiable. N is simultaneously the airtime cost,
    the verification latency and the DoS amplification factor.
    """
    if len(tag) != COMPAT_TIER_II_TAG_BYTES:
        raise ValueError(f"a Tier II tag is {COMPAT_TIER_II_TAG_BYTES} bytes, "
                         f"got {len(tag)}")
    page = compat_attest_page(COMPAT_SUBTYPE_TIER_II)
    return (bytes([page | (HR_PAGE_TOGGLE if toggle else 0),
                   _u8(window_index)]) + bytes(tag))


def decode_compat_attest_tier2(payload: bytes) -> dict:
    return {
        "page": payload[0] & HR_PAGE_NUMBER_MASK,
        "toggle": bool(payload[0] & HR_PAGE_TOGGLE),
        "kind": "attestation",
        "subtype": (payload[0] & HR_PAGE_NUMBER_MASK) & 0x0F,
        "window_index": payload[1],
        "tag": bytes(payload[2:8]),
    }


_COMPAT_DECODERS = {
    COMPAT_PAGE_BEACON: decode_compat_beacon_frame,
    COMPAT_PAGE_ATTEST_TIER_I: decode_compat_attest_tier1,
    COMPAT_PAGE_ATTEST_TIER_II: decode_compat_attest_tier2,
}


# ---------------------------------------------------------------------------
# The RadiANT telemetry envelope, device type 0x60
#
# Mirror of src/profiles/; docs/radiant-telemetry.md section 10 explains the
# split (native_sim doesn't build on Windows, so this is the only layer a
# developer can iterate against locally; the same vectors feed the C decoders).
#
# The envelope, not a sensor: a node publishes a schema and a receiver decodes
# typed values against it having never heard of the node before. Section 6 of
# that doc is normative.
# ---------------------------------------------------------------------------

RADIANT_TLM_DEVICE_TYPE = 0x60
# Fixed at 5, because a searching receiver matches on it. Not a node choice.
RADIANT_TLM_TRANS_TYPE = 0x05
RADIANT_TLM_VERSION = 1
#: Versions 1..7 are layout-compatible and decode by the v1 layout, ignoring
#: what they do not know; 0 and 8..15 are rejected (radiant-telemetry.md 6).
RADIANT_TLM_VERSION_LAYOUT_MAX = 7
RADIANT_TLM_RF_INDEX_DEFAULT = 57
RADIANT_TLM_RF_INDEX_MAX = 124
# The period this project's simulated 0x60 nodes choose. NOT a property of the
# device type: 0x60's period is per-node, announced in descriptor frame 0, so
# docs/profile-registry.md records "per-node" and the checker skips it here.
RADIANT_TLM_PERIOD_DEFAULT = 8182

#: Suffix on an exact-loss scope ("slot (upper bound)") when 0x60's slot
#: counter outran the clock: a host-driven master that refills twice in one
#: period counts a slot that was never sent, and that slot reads as lost.
LOSS_UPPER_BOUND_SUFFIX = "(upper bound)"


def is_upper_bound(scope) -> bool:
    """True when an ant_verify exact-loss scope is only an upper bound.

    Here rather than in ant_verify so the pyusb-free readers (ant_compare)
    match the suffix in the same place ant_verify writes it.
    """
    return isinstance(scope, str) and scope.endswith(LOSS_UPPER_BOUND_SUFFIX)

# The profile device types: the SAME envelope with a pinned schema. A profile
# adds a device type number and a required field set - no codec, no page
# layout, no parser of its own. See docs/device-profiles.md sections 1 and 5.
#
# Unlike 0x60 these DO fix a period: it's a property of the profile rather than
# the node, so a receiver can budget a window from the device type alone.
# scripts/check_profile_registry.py cross-checks both against
# docs/profile-registry.md.
CGM_DEVICE_TYPE = 0x61
# 65535 counts is the slowest strictly-periodic ANT master there is (~0.5 Hz).
# A CGM produces a new value every ~5 MINUTES, so anything faster is spent
# retransmitting a value the receiver already has.
CGM_PERIOD = 65535

# 0x62 is NOT one of those any more: it is the fan, component kind 8 of the
# Equipment Component Service (docs/radiant-actuator.md, docs/device-profiles.md
# 3.27), status `provisional`, with its own pages rather than the 0x60
# envelope. Its old 0x60-envelope smart fan was withdrawn on 2026-12-18.
FAN_DEVICE_TYPE = 0x62
# 8192 counts (4.00 Hz), and the reason is latency rather than data rate: an
# inbound command reaches a node only near that node's own transmit slot, so on
# an actuator the channel period IS the command latency. 8192 gives 250 ms.
FAN_PERIOD = 8192

RADIANT_TLM_MAX_FIELDS = 14
RADIANT_TLM_MAX_FRAMES = 16      # two header frames plus up to 14 field frames
RADIANT_TLM_FRAME_LEN = 8

PAGE_TLM_DESCRIPTOR = 0x00
PAGE_TLM_DATA_FIRST = 0x01
PAGE_TLM_DATA_LAST = 0x0F
PAGE_TLM_COMMAND = 0x10
PAGE_TLM_COMMAND_ACK = 0x11

# 119 / 120, cycle length 121 - same numbers as COMMON_PAGE_INTERVAL above, for
# the same reason; named separately since the envelope states it explicitly.
RADIANT_TLM_CYCLE = 121
RADIANT_TLM_SLOT_PAGE_80 = 119
RADIANT_TLM_SLOT_PAGE_81 = 120

# Frame 0 flags, byte [7].
#
# THE FORWARD-COMPATIBILITY RULE: bits 7..4 are TRANSFORM flags - an
# unimplemented one means a receiver must not decode the node's data pages
# (fail closed). Bits 3..0 are INFORMATIONAL, describing the node rather than
# the layout, so an unknown one is ignored (fail open).
TLM_FLAG_X_CONF = 0x80
TLM_FLAG_X_AUTH = 0x40
TLM_FLAG_RSVD_5 = 0x20
TLM_FLAG_RSVD_4 = 0x10
# Bit 3 was X_PRIV (ADR 0006 rejected CONTINUOUS per-128-second rotation).
# Per-boot re-roll (identity Tier 2) needs no bit: a re-rolled node is
# indistinguishable on air from a provisioned one. Reserved rather than
# reused - a privacy posture announced in the clear is itself a leak.
TLM_FLAG_RSVD_3 = 0x08
TLM_FLAG_SPARSE = 0x04
TLM_FLAG_OFF_RF57 = 0x02
TLM_FLAG_LR_PHY = 0x01

TLM_FLAG_TRANSFORM_MASK = 0xF0
TLM_FLAG_INFO_MASK = 0x0F

# MAC window W. Encoding 0 means W=1, an inline 16-bit tag, which is reserved
# for the reliable-command page and refused on a data page. The set is not
# arbitrary: the spread MAC self-synchronises across loss only because W
# divides both 256 and 65536.
TLM_W_CODE_RESERVED, TLM_W_CODE_2, TLM_W_CODE_4, TLM_W_CODE_8 = 0, 1, 2, 3
# Sparse repeat count k. 3x is the documented default.
TLM_K_CODE_1, TLM_K_CODE_2, TLM_K_CODE_3, TLM_K_CODE_5 = 0, 1, 2, 3
TLM_REPEATS = {TLM_K_CODE_1: 1, TLM_K_CODE_2: 2, TLM_K_CODE_3: 3,
               TLM_K_CODE_5: 5}

# Width codes, section 6. The gaps are not accidents - 1, 2, 4 and 6 bits exist
# for the boolean and small-enum types of class 0x00-0x0F - and 13..15 are
# reserved, so a code outside this table is rejected rather than guessed at.
TLM_WIDTHS = (1, 2, 4, 6, 8, 10, 12, 16, 20, 24, 32, 40, 48)

# The field-type vocabulary, section 7: code -> (name, canonical unit).
#
# Kept here, not in a bridge: a host gets a TABLE LOOKUP instead of a per-node
# adapter, so adding a field to a node adds zero lines anywhere else. A
# quantity with no Matter cluster is still first class - Matter has no
# heart-rate quantity, and heart rate is this envelope's headline example.
TLM_TYPES = {
    0x01: ("boolean state", "0/1"),
    0x02: ("occupancy", "0/1"),
    0x03: ("contact", "0/1"),
    0x04: ("on/off actuator state", "0/1"),
    0x05: ("lock state", "enum"),
    0x10: ("temperature", "K"),
    0x11: ("relative humidity", "%"),
    0x12: ("pressure", "Pa"),
    0x13: ("illuminance", "lx"),
    0x14: ("length", "m"),
    0x15: ("mass", "kg"),
    0x16: ("speed", "m/s"),
    0x17: ("acceleration", "m/s^2"),
    0x18: ("angle", "rad"),
    0x19: ("angular rate", "rad/s"),
    0x1A: ("force", "N"),
    0x1B: ("torque", "N.m"),
    0x1C: ("active power", "W"),
    0x1D: ("voltage", "V"),
    0x1E: ("current", "A"),
    0x1F: ("frequency", "Hz"),
    0x20: ("volumetric flow", "m^3/s"),
    0x21: ("gas concentration", "ppm"),
    0x22: ("mass concentration", "ug/m^3"),
    0x23: ("sound pressure level", "dB SPL"),
    0x24: ("percentage", "%"),
    0x25: ("battery state of charge", "%"),
    0x26: ("heart rate", "bpm"),          # non-SI, one of the two exceptions
    # An INSTANTANEOUS duration, not 0x37: class 0x30-0x3F requires the
    # accumulate bit, so "duration" there can only express a running total. An
    # RR interval and a CGM's reading age are single measured spans, not
    # totals. docs/radiant-telemetry.md section 7 named this gap deliberately.
    0x27: ("time interval", "s"),
    # Molar concentration. Blood glucose is the first user, but the type names
    # the quantity, not the application - "blood glucose" would fragment the
    # vocabulary into near-duplicate types. 1 mmol/L is EXACTLY 1 mol/m^3, so
    # the canonical SI unit is already the clinical one.
    0x28: ("substance concentration", "mol/m^3"),
    # Events per minute: running strides/min, pedal rpm. Non-SI, the second of
    # the two exceptions - every ANT+ and BLE profile carrying a cadence states
    # it per minute, and RD's 1/32 strides/min is exact at raw*3125, exp -5.
    0x29: ("cadence", "1/min"),           # non-SI, one of the two exceptions
    0x30: ("energy", "J"),
    0x31: ("charge", "C"),
    0x32: ("volume", "m^3"),
    0x33: ("mass, cumulative", "kg"),
    0x34: ("distance", "m"),
    0x35: ("revolutions", "count"),
    0x36: ("event count", "count"),
    0x37: ("duration", "s"),
    0x40: ("generic enum", "enum"),
    0x41: ("HVAC system mode", "enum"),
    0x42: ("fan mode", "enum"),
    0x50: ("opaque", "bytes"),
}

TLM_CLASS_ACC_FIRST, TLM_CLASS_ACC_LAST = 0x30, 0x3F

# Section 7's "Integral partner" column, transcribed. Section 5's rule is the
# reason it matters: "anything integrable is published as an accumulating
# field", and the accumulator is authoritative.
TLM_INTEGRAL_PARTNER = {
    0x15: 0x33,   # mass          -> mass, cumulative
    0x16: 0x34,   # speed         -> distance
    0x19: 0x35,   # angular rate  -> revolutions
    0x1B: 0x30,   # torque        -> energy
    0x1C: 0x30,   # active power  -> energy
    0x1E: 0x31,   # current       -> charge
    0x1F: 0x36,   # frequency     -> event count
    0x20: 0x32,   # volumetric flow -> volume
}

# The subset of the above where the accumulator is LITERALLY the time integral
# of the instantaneous field in canonical SI units, so a receiver can check one
# against the other with no constant of its own.
#
# The exclusions are the point of having two tables. Angular rate is rad/s and
# revolutions is a count, so that pair needs a 2*pi; torque needs an angular
# rate it does not have; mass to cumulative mass is not a time integral at all.
# A verifier using the full table would be inventing physics.
TLM_TIME_INTEGRAL_PARTNER = {
    0x16: 0x34,   # m/s     -> m
    0x1C: 0x30,   # W       -> J
    0x1E: 0x31,   # A       -> C
    0x1F: 0x36,   # Hz      -> count
    0x20: 0x32,   # m^3/s   -> m^3
}


def tlm_type_is_accumulating(type_code: int) -> bool:
    """Class 0x30-0x3F.

    Everything in that class MUST carry the accumulate bit - that is what the
    class is for, and a descriptor that clears it is malformed. Cheaper to
    reject at the encoder than to have every receiver discover the same
    malformed node separately.
    """
    return TLM_CLASS_ACC_FIRST <= type_code <= TLM_CLASS_ACC_LAST


def tlm_width_for_code(code: int) -> int:
    if not 0 <= code < len(TLM_WIDTHS):
        raise ValueError(f"width code {code} is reserved")
    return TLM_WIDTHS[code]


def tlm_code_for_width(bits: int) -> int:
    try:
        return TLM_WIDTHS.index(bits)
    except ValueError:
        raise ValueError(f"no width code names {bits} bits") from None


# ---------------------------------------------------------------------------
# The MSB-first bit packer
#
# Twin of src/profiles/radiant_profile_bits.c; vectors in tools/test_ant_pages.py are
# shared with radiant/tests/src/test_profiles.c.
#
# Section 6: bit packing is MSB-first, both across bytes and within a value's
# width - deliberately the opposite of every other (byte-aligned,
# little-endian) page here, since little-endian bit order is ambiguous.
# Bit offset 0 is the MSB of the first byte of the area (payload byte [2] of a
# data page). No alignment requirement: a 6-bit field may start at offset 7,
# since the descriptor carries an explicit bit offset per field.
# ---------------------------------------------------------------------------


def _bits_check(area_bits: int, bit_off: int, width: int) -> None:
    if width <= 0 or width > 48:
        raise ValueError(f"width {width} is not 1..48 bits")
    if bit_off + width > area_bits:
        raise ValueError(
            f"a {width}-bit field at offset {bit_off} runs past the end of a "
            f"{area_bits}-bit field area")


def pack_bits(area: bytearray, area_bits: int, bit_off: int, width: int,
              value: int) -> bytearray:
    """Write `width` bits of `value` at `bit_off`, MSB first.

    Bits above `width` are dropped rather than rejected. Section 5: the
    transmitted value of an accumulating field is a running total in the
    field's declared width and it is MEANT to wrap, so refusing here would push
    the masking - and therefore the wrap semantics - out to every caller.
    """
    _bits_check(area_bits, bit_off, width)
    value &= (1 << width) - 1
    for i in range(width):
        bit = bit_off + i
        mask = 0x80 >> (bit & 7)
        if (value >> (width - 1 - i)) & 1:
            area[bit >> 3] |= mask
        else:
            area[bit >> 3] &= 0xFF ^ mask
    return area


def unpack_bits(area: bytes, area_bits: int, bit_off: int, width: int) -> int:
    """The exact inverse. Zero-extended; see tlm_sign_extend()."""
    _bits_check(area_bits, bit_off, width)
    value = 0
    for i in range(width):
        bit = bit_off + i
        value <<= 1
        if area[bit >> 3] & (0x80 >> (bit & 7)):
            value |= 1
    return value


def tlm_sign_extend(raw: int, width: int) -> int:
    """Sign-extend a raw value of `width` bits.

    Separate from the unpack because `signed` is a property of the field, not
    of the packing - and a receiver differencing two ACCUMULATING readings
    must do so in the field's own width, or hit the "one absurd sample per
    wrap" bug section 5 warns about.
    """
    if width <= 0 or width >= 64:
        return raw
    sign = 1 << (width - 1)
    return raw - (sign << 1) if raw & sign else raw


# ---------------------------------------------------------------------------
# The descriptor, page 0x00
# ---------------------------------------------------------------------------


@dataclasses.dataclass
class TlmField:
    """One field descriptor - one of frames 2..N.

    `page` and `bit_offset` make this a SCHEMA, not a fixed format: turning
    X_AUTH on shrinks the field area from 48 to 40 bits and moves nothing - a
    republished descriptor with a new schema id, picked up within one cycle.
    """

    id: int
    type: int
    page: int
    bit_offset: int
    width_code: int
    accumulate: bool = False
    signed: bool = False
    exponent: int = 0

    @property
    def width(self) -> int:
        return tlm_width_for_code(self.width_code)


# ---------------------------------------------------------------------------
# The schedule block - frame 1 byte [3] bits 3..0, plus one frame
#
# Mirror of include/radiant/radiant_profile_schedule.h. Three things live in the
# descriptor because it's a standing pointer a node already transmits: a
# clock-accuracy ceiling, a published downlink window, and the coding
# rate / TX power that the long-range PHY phase must not get to name twice.
#
# The clock ladder is the sync-handoff page's (TLM_CLK_* below), reused not
# restated, plus a "stated" bit: a handoff's code 0 can mean 500 ppm because
# it's only ever sent by a receiver that already knows something, but a
# descriptor's zeros are what every pre-block node transmits and must not be
# read as a claim.
# ---------------------------------------------------------------------------

TLM_SCHED_CLK_STATED = 0x08      # frame 1 byte [3] bit 3
TLM_SCHED_CLK_MASK = 0x07        # bits 2..0

TLM_SCHED_AREA_BITS = 48
TLM_SCHED_DWELL_OFF, TLM_SCHED_DWELL_W = 0, 3
TLM_SCHED_INTERVAL_OFF, TLM_SCHED_INTERVAL_W = 3, 12
TLM_SCHED_PHASE_OFF, TLM_SCHED_PHASE_W = 15, 16
TLM_SCHED_CODING_OFF, TLM_SCHED_CODING_W = 31, 3
TLM_SCHED_POWER_OFF, TLM_SCHED_POWER_W = 34, 8
TLM_SCHED_RSVD_OFF, TLM_SCHED_RSVD_W = 42, 6

# The interval is in units of 1/32 s: 12 bits reach 128 s, past the 60 s
# heartbeat that motivates the field. Not the 1/32768 s counts the period uses,
# because 16 bits of those stop at 2 s and 2 s is the example duty, not the
# ceiling. The phase IS in those counts: a fraction of a 2 s interval quantises
# at 244 us, half the 500 us dwell it points at.
TLM_TICKS_PER_S = 32768          # the protocol's clock, everywhere
TLM_SCHED_INTERVAL_HZ = 32
TLM_SCHED_INTERVAL_COUNTS = TLM_TICKS_PER_S // TLM_SCHED_INTERVAL_HZ
TLM_SCHED_INTERVAL_MAX = (1 << TLM_SCHED_INTERVAL_W) - 1
TLM_SCHED_PHASE_MAX = (1 << TLM_SCHED_PHASE_W) - 1

TLM_SCHED_DWELL_US = (250, 500, 1000, 2000, 4000, 8000, 16000, 32000)
TLM_SCHED_DWELL_CODE_MAX = len(TLM_SCHED_DWELL_US) - 1

# The coding-rate vocabulary the long-range PHY phase inherits. "yes" in the
# registry's LR PHY column does not let a consumer budget a window - at eight
# bytes an S=8 frame is ~1.23 ms against ~150 us at 1 M - so the rate is named
# on the wire from the first block that can carry it. S=2 is DEFINED and NOT
# IMPLEMENTED on purpose: a later second rate becomes a value rather than a
# format break, and refusing to announce it stops anything claiming a rate no
# code transmits.
TLM_CODING_NONE = 0
TLM_CODING_S8 = 1
TLM_CODING_S2 = 2
TLM_CODING_KBPS = {TLM_CODING_NONE: 1000, TLM_CODING_S8: 125, TLM_CODING_S2: 500}
TLM_CODING_IMPLEMENTED = (TLM_CODING_NONE, TLM_CODING_S8)

# Announced TX power, int8 dBm EIRP, biased by 100 on the wire so that the byte
# 0 can mean "not stated" - 0 dBm is a real power and cannot double as silence,
# and without the bias an all-defaulted block would announce one.
TLM_TX_POWER_UNSTATED = -128
TLM_TX_POWER_MIN = -40
TLM_TX_POWER_MAX = 20
TLM_TX_POWER_BIAS = 100

# What the receiver's own end of the clock budget is worth, in ppm; matches the
# 25 us per-period drift constant in radiant_channel.h on both sides.
TLM_CLK_PPM_RECEIVER = 50


def tlm_sched_dwell_us(dwell_code: int) -> int:
    """Microseconds the node listens once it opens the window."""
    if not 0 <= dwell_code <= TLM_SCHED_DWELL_CODE_MAX:
        raise ValueError(f"dwell code {dwell_code} is not 0..7")
    return TLM_SCHED_DWELL_US[dwell_code]


def tlm_sched_coding_kbps(coding: int) -> int:
    """The air rate a consumer budgets a window with, or 0 for a reserved
    code."""
    return TLM_CODING_KBPS.get(coding, 0)


def tlm_sched_clk_ppm(nibble: int) -> int:
    """The ppm ceiling frame 1 byte [3]'s low nibble announces, or 0 for a node
    that announces nothing - which is every node built before this block."""
    if not nibble & TLM_SCHED_CLK_STATED:
        return 0
    return tlm_clock_ppm(nibble & TLM_SCHED_CLK_MASK)


def tlm_sched_clk_nibble(code: int, stated: bool) -> int:
    """Build the nibble. Anything outside the ladder announces nothing, which is
    silence rather than a wrong claim."""
    if not stated or code not in TLM_CLK_PPM_CEILING:
        return 0
    return TLM_SCHED_CLK_STATED | (code & TLM_SCHED_CLK_MASK)


@dataclasses.dataclass
class TlmSchedule:
    """The schedule frame's 48 bits.

    Every default is the value that announces nothing, so `TlmSchedule()` is
    48 zero bits on the wire.
    """

    dl_interval: int = 0        # units of 1/32 s; 0 = no downlink window
    dl_phase: int = 0           # counts of 1/32768 s from the carrying frame
    dl_dwell: int = 0           # code 0..7
    coding: int = TLM_CODING_NONE
    tx_power_dbm: int = TLM_TX_POWER_UNSTATED

    @property
    def interval_counts(self) -> int:
        return self.dl_interval * TLM_SCHED_INTERVAL_COUNTS

    def listen_at(self, t_carrier_us: int, k: int = 0):
        """The k-th listen window after the frame that announced it, on the
        RECIPIENT's clock. None when there is no window."""
        if not self.dl_interval:
            return None
        counts = self.dl_phase + k * self.interval_counts
        return t_carrier_us + counts * 1000000 // TLM_TICKS_PER_S


def _tlm_sched_validate(s: TlmSchedule, lr_phy: bool, clk_ppm: int) -> None:
    """The same list src/profiles/radiant_profile_schedule.c carries. The two must
    refuse the same blocks or the C node and the Python simulator are not the
    same node."""
    if not 0 <= s.dl_interval <= TLM_SCHED_INTERVAL_MAX:
        raise ValueError("the downlink interval is 12 bits of 1/32 s")
    if not 0 <= s.dl_phase <= TLM_SCHED_PHASE_MAX:
        raise ValueError("the downlink phase is 16 bits of 1/32768 s")
    if not 0 <= s.dl_dwell <= TLM_SCHED_DWELL_CODE_MAX:
        raise ValueError(f"dwell code {s.dl_dwell} is not 0..7")
    if not 0 <= s.coding < (1 << TLM_SCHED_CODING_W):
        raise ValueError("the coding rate is 3 bits")
    if (s.tx_power_dbm != TLM_TX_POWER_UNSTATED
            and not TLM_TX_POWER_MIN <= s.tx_power_dbm <= TLM_TX_POWER_MAX):
        raise ValueError(f"announced TX power {s.tx_power_dbm} dBm is outside "
                         f"{TLM_TX_POWER_MIN}..{TLM_TX_POWER_MAX}")

    # Frame 0's long-range bit and this field are two statements about one PHY.
    if lr_phy != (s.coding != TLM_CODING_NONE):
        raise ValueError("the long-range flag and the coding rate disagree "
                         "about which PHY this node is using")

    if not s.dl_interval:
        if s.dl_phase or s.dl_dwell:
            raise ValueError("a node that opens no downlink window announces "
                             "no phase and no dwell")
        return

    if s.dl_phase >= s.interval_counts:
        raise ValueError("a phase at or past the interval is a window in the "
                         "next cycle described as one in this one")

    # The dwell must cover the clock error accumulated between the frame that
    # announces the window and the window itself, in both directions - so twice
    # the drift. A 500 ppm node pointing 2 s ahead has drifted a millisecond by
    # the time it opens.
    if clk_ppm:
        phase_us = s.dl_phase * 1000000 // TLM_TICKS_PER_S
        drift_us = phase_us * (clk_ppm + TLM_CLK_PPM_RECEIVER) // 1000000
        if tlm_sched_dwell_us(s.dl_dwell) < 2 * drift_us:
            raise ValueError(
                f"a {tlm_sched_dwell_us(s.dl_dwell)} us dwell cannot cover "
                f"{drift_us} us of drift at {clk_ppm} ppm - the receiver "
                "commanding this node would miss the window")


def encode_tlm_schedule(s: TlmSchedule, lr_phy: bool = False,
                        clk_ppm: int = 0) -> bytes:
    """Bytes [2..7] of the schedule frame."""
    _tlm_sched_validate(s, lr_phy, clk_ppm)
    if s.coding not in TLM_CODING_IMPLEMENTED:
        raise ValueError(f"coding rate {s.coding} is defined and not built: "
                         "nothing may announce a rate no code transmits")

    body = bytearray(TLM_SCHED_AREA_BITS // 8)
    pack_bits(body, TLM_SCHED_AREA_BITS, TLM_SCHED_DWELL_OFF,
              TLM_SCHED_DWELL_W, s.dl_dwell)
    pack_bits(body, TLM_SCHED_AREA_BITS, TLM_SCHED_INTERVAL_OFF,
              TLM_SCHED_INTERVAL_W, s.dl_interval)
    pack_bits(body, TLM_SCHED_AREA_BITS, TLM_SCHED_PHASE_OFF,
              TLM_SCHED_PHASE_W, s.dl_phase)
    pack_bits(body, TLM_SCHED_AREA_BITS, TLM_SCHED_CODING_OFF,
              TLM_SCHED_CODING_W, s.coding)
    if s.tx_power_dbm != TLM_TX_POWER_UNSTATED:
        pack_bits(body, TLM_SCHED_AREA_BITS, TLM_SCHED_POWER_OFF,
                  TLM_SCHED_POWER_W, s.tx_power_dbm + TLM_TX_POWER_BIAS)
    # The reservation stays zero, per section 11.
    return bytes(body)


def decode_tlm_schedule(body, lr_phy: bool = False,
                        clk_ppm: int = 0) -> TlmSchedule:
    """The inverse.

    A coding rate this build cannot use is NOT an error here: the rate
    describes the node, not the layout of these bytes, so a receiver decodes
    it and then declines the channel.
    """
    body = bytes(body)
    if len(body) != TLM_SCHED_AREA_BITS // 8:
        raise ValueError("the schedule block is 6 bytes")
    # Bits 42..47 are the next informational flags and are IGNORED here, as in
    # radiant_profile_sched_unpack(): a layout-compatible version 2..7 node may set one.

    power = unpack_bits(body, TLM_SCHED_AREA_BITS, TLM_SCHED_POWER_OFF,
                        TLM_SCHED_POWER_W)
    if power:
        power -= TLM_TX_POWER_BIAS
        if not TLM_TX_POWER_MIN <= power <= TLM_TX_POWER_MAX:
            raise ValueError(f"announced TX power {power} dBm is outside the "
                             "range this block may carry")
    else:
        power = TLM_TX_POWER_UNSTATED

    s = TlmSchedule(
        dl_dwell=unpack_bits(body, TLM_SCHED_AREA_BITS, TLM_SCHED_DWELL_OFF,
                             TLM_SCHED_DWELL_W),
        dl_interval=unpack_bits(body, TLM_SCHED_AREA_BITS,
                                TLM_SCHED_INTERVAL_OFF, TLM_SCHED_INTERVAL_W),
        dl_phase=unpack_bits(body, TLM_SCHED_AREA_BITS, TLM_SCHED_PHASE_OFF,
                             TLM_SCHED_PHASE_W),
        coding=unpack_bits(body, TLM_SCHED_AREA_BITS, TLM_SCHED_CODING_OFF,
                           TLM_SCHED_CODING_W),
        tx_power_dbm=power,
    )
    _tlm_sched_validate(s, lr_phy, clk_ppm)
    return s


@dataclasses.dataclass
class TlmDescriptor:
    schema_id: int
    period: int                  # counts of 1/32768 s; 0 = asynchronous
    fields: list = dataclasses.field(default_factory=list)
    version: int = RADIANT_TLM_VERSION
    rf_index: int = RADIANT_TLM_RF_INDEX_DEFAULT
    flags: int = 0
    heartbeat_s: int = 0
    w_code: int = 0
    k_code: int = 0
    epoch: int = 0
    # The schedule block. Both halves default to silence: a node that
    # announces neither is not merely compatible with a pre-block node, it is
    # indistinguishable from one.
    clock_stated: bool = False
    # Literal 0, not TLM_CLK_UNKNOWN (defined below in the handoff section):
    # a dataclass default is evaluated at import time.
    clock_accuracy: int = 0
    schedule: object = None      # a TlmSchedule, or None for no schedule frame
    # Receiver-side only, never encoded and never compared: True when the set
    # this came from carried a descriptor authentication frame that verified.
    # Only decode_tlm_descriptor(..., auth=...) sets it.
    authenticated: bool = dataclasses.field(default=False, compare=False)
    # Receiver-side only, never encoded and never compared: True when this
    # came through decode_tlm_descriptor(..., auth=...), whatever the verdict.
    # The receiver holds the key, so a set it could not verify - a wholly
    # plain one included - may not decode data. The C `keyed` field.
    keyed: bool = dataclasses.field(default=False, compare=False)

    @property
    def field_area_bits(self) -> int:
        # With X_AUTH on, byte [7] is the spread-MAC tag byte and the field
        # area is bits 0..39.
        return 40 if self.flags & TLM_FLAG_X_AUTH else 48

    @property
    def may_decode_data(self) -> bool:
        """The forward-compatibility rule, in one place.

        False when reserved transform bit 5 or 4 is set (nothing implements
        them). With X_CONF or X_AUTH, True only when `authenticated` - the
        schema's authentication frame verified. With no transform, True -
        unless `keyed`: a receiver holding the key decodes only what verified,
        so a plain set it took is refused.

        True is about the SCHEMA: the data bytes must still have come through
        the secured receive path, decrypted and carrying a verdict, and gating
        each packet on that verdict is the caller's job. A receiver that gets
        False has still learned the node's identity, period, RF index and
        schema - fail closed means "do not decode", not "do not listen".
        """
        if self.flags & (TLM_FLAG_RSVD_5 | TLM_FLAG_RSVD_4):
            return False
        if self.flags & TLM_FLAG_TRANSFORM_MASK:
            return self.authenticated
        if self.keyed:
            return self.authenticated
        return True

    @property
    def frame_count(self) -> int:
        # Two header frames, the schedule frame if the node sends one, one per
        # field, then the descriptor authentication frame whenever a transform
        # bit is set. The authentication frame takes the last slot, so the
        # schedule frame takes index 2 rather than the end.
        return (2 + (1 if self.schedule is not None else 0) + len(self.fields)
                + (1 if self.flags & TLM_FLAG_TRANSFORM_MASK else 0))

    @property
    def clock_ppm(self) -> int:
        """The ceiling this descriptor announces, or 0 for a node that
        announces nothing."""
        return tlm_sched_clk_ppm(tlm_sched_clk_nibble(self.clock_accuracy,
                                                      self.clock_stated))

    @property
    def data_pages(self) -> list:
        """The node's rotation, ascending - derived from the schema rather than
        configured alongside it, because two places to say which pages exist is
        one place and one drift."""
        return sorted({f.page for f in self.fields})

    def field_by_id(self, field_id: int):
        for f in self.fields:
            if f.id == field_id:
                return f
        return None


def _tlm_validate(d: TlmDescriptor, decoding: bool = False) -> None:
    """Every check here exists because the failure it prevents is silent on air.

    See src/profiles/radiant_profile_telemetry.c, which carries the same list - the C
    node and the Python simulator must refuse identical descriptors.
    """
    # A node WRITES version 1; a receiver also accepts 2..7 (decode has already
    # judged the announced version), so the decode path skips this one check.
    if not decoding and d.version != RADIANT_TLM_VERSION:
        raise ValueError(f"envelope version {d.version} is not implemented")
    if len(d.fields) > RADIANT_TLM_MAX_FIELDS:
        raise ValueError("15 field descriptors is reserved for an extended "
                         "descriptor, not a longer set")
    if not 0 <= d.rf_index <= RADIANT_TLM_RF_INDEX_MAX:
        raise ValueError(f"RF index {d.rf_index} is outside 0..124")
    if d.flags & TLM_FLAG_RSVD_3:
        raise ValueError("descriptor INFO bit 3 is reserved-must-be-zero "
                         "(it was X_PRIV; see ADR 0006)")

    off_57 = bool(d.flags & TLM_FLAG_OFF_RF57)
    if off_57 != (d.rf_index != RADIANT_TLM_RF_INDEX_DEFAULT):
        raise ValueError("the off-57 flag and byte [6] disagree about the "
                         "node's own frequency")

    sparse = bool(d.flags & TLM_FLAG_SPARSE)
    if sparse:
        # Zero is invalid for a sparse node: without a heartbeat a receiver
        # cannot tell a quiet node from a dead one.
        if not 1 <= d.heartbeat_s <= 255:
            raise ValueError("a sparse node needs a heartbeat interval")
        if d.k_code not in TLM_REPEATS:
            raise ValueError(f"sparse repeat code {d.k_code} is not 0..3")
    else:
        if d.heartbeat_s:
            raise ValueError("heartbeat_s is meaningless off sparse mode")
        if d.k_code:
            raise ValueError("the repeat count is meaningless off sparse mode")
        if d.period == 0:
            raise ValueError("asynchronous (period 0x0000) has no slot "
                             "discipline and needs the sparse flag")
    if not 0 <= d.period <= 0xFFFF:
        raise ValueError("period is 16 bits")

    # Section 11: every reservation is populated with zeros in v1.
    if d.flags & TLM_FLAG_X_AUTH:
        if d.w_code not in (TLM_W_CODE_2, TLM_W_CODE_4, TLM_W_CODE_8):
            raise ValueError("W=1 is the command page's inline tag and is "
                             "refused on a data page")
    elif d.w_code:
        raise ValueError("the MAC window is reserved while no transform is on")

    # The schedule block, checked only where it is announced. A descriptor that
    # sends no schedule frame is not consulted about one.
    if d.clock_stated:
        if d.clock_accuracy not in TLM_CLK_PPM_CEILING:
            raise ValueError(f"clock accuracy code {d.clock_accuracy} is not "
                             "on the ladder")
    elif d.clock_accuracy:
        raise ValueError("a ladder code with nothing stating it goes on the "
                         "air as three zero bits, so the caller and the wire "
                         "would disagree about what this node announced")
    if d.schedule is not None:
        _tlm_sched_validate(d.schedule, bool(d.flags & TLM_FLAG_LR_PHY),
                            d.clock_ppm)

    seen_ids = set()
    spans = {}
    for f in d.fields:
        if not PAGE_TLM_DATA_FIRST <= f.page <= PAGE_TLM_DATA_LAST:
            raise ValueError(f"field {f.id} names page 0x{f.page:02X}, which "
                             "is not a data page")
        width = tlm_width_for_code(f.width_code)
        if f.bit_offset + width > d.field_area_bits:
            raise ValueError(f"field {f.id} runs past the end of the "
                             f"{d.field_area_bits}-bit field area")
        if tlm_type_is_accumulating(f.type) and not f.accumulate:
            raise ValueError(f"field {f.id} is an accumulating-class type "
                             "with the accumulate bit clear")
        if f.id in seen_ids:
            raise ValueError(f"two fields share id {f.id}")
        seen_ids.add(f.id)
        for other_off, other_width, other_id in spans.get(f.page, ()):
            if (f.bit_offset < other_off + other_width
                    and other_off < f.bit_offset + width):
                raise ValueError(f"fields {other_id} and {f.id} overlap in "
                                 f"page 0x{f.page:02X}")
        spans.setdefault(f.page, []).append((f.bit_offset, width, f.id))
        if not -128 <= f.exponent <= 127:
            raise ValueError("the scale exponent is an int8")


# ---------------------------------------------------------------------------
# The descriptor authentication frame - radiant-telemetry.md section 6,
# radiant-security.md 5.3. The last frame of any set announcing a transform:
#
#   tag = CMAC(KDF(K_root, "auth", epoch, base_devnum),
#              nonce_block(epoch, devnum, schema_id, 0x03) || bodies)[0..5]
#
# bodies = bytes [2..7] of every frame before it, as on air. The MAC itself is
# tools/radiant_crypto.py's desc_auth_tag(); this module frames, and reaches
# for that one function lazily so importing ant_pages still pulls in no
# cryptography.
# ---------------------------------------------------------------------------

TLM_AUTH_TAG_LEN = 6
# How far forward a receiver searches for an epoch frame 1 does not carry.
TLM_AUTH_EPOCH_SPAN = 16


@dataclasses.dataclass
class TlmDescAuth:
    """What sealing or verifying a descriptor set needs.

    `devnum` is the on-air device number (the nonce's), `base_devnum` the
    provisioned one (the KDF's). `epoch` is the REAL epoch; frame 1 carries it
    only when `epoch_is_time` (TODO item 4), zero otherwise. A receiver's
    epoch and epoch_is_time are ignored - the epoch is what it searches for.
    """
    k_root: bytes
    devnum: int
    base_devnum: int
    epoch: int = 0
    epoch_is_time: bool = False


def _desc_auth_mac(auth: TlmDescAuth, epoch: int, frames) -> bytes:
    import importlib
    import os
    import sys
    here = os.path.dirname(os.path.abspath(__file__))
    if here not in sys.path:
        sys.path.insert(0, here)
    rc = importlib.import_module("radiant_crypto")
    return rc.desc_auth_tag(auth.k_root, epoch, auth.devnum, auth.base_devnum,
                            frames[0][3], [bytes(f[2:8]) for f in frames[:-1]])


def _tlm_check_transforms(d: TlmDescriptor) -> None:
    """radiant_profile_telemetry.c's check_transforms(), for a sealed set."""
    if d.flags & (TLM_FLAG_RSVD_5 | TLM_FLAG_RSVD_4):
        raise ValueError("transform bits 5 and 4 are reserved and specified "
                         "by nothing")
    if not d.flags & TLM_FLAG_TRANSFORM_MASK:
        raise ValueError("nothing to seal: no transform bit is set")
    if d.flags & TLM_FLAG_X_AUTH and d.flags & TLM_FLAG_SPARSE:
        raise ValueError("X_AUTH with the sparse flag never verifies: the "
                         "spread tag lags one window (TODO item 7)")


def tlm_desc_auth_tag(frames, auth: TlmDescAuth, epoch: int | None = None
                      ) -> bytes:
    """The tag over a complete set's first n-1 frames, under `epoch`
    (default: auth.epoch)."""
    frames = [bytes(f[:RADIANT_TLM_FRAME_LEN]) for f in frames]
    if not 3 <= len(frames) <= RADIANT_TLM_MAX_FRAMES:
        raise ValueError("a sealed set is 3..16 frames")
    return _desc_auth_mac(auth, auth.epoch if epoch is None else epoch, frames)


def tlm_desc_auth_verify(frames, auth: TlmDescAuth,
                         epoch: int | None = None) -> bool:
    import hmac
    frames = [bytes(f[:RADIANT_TLM_FRAME_LEN]) for f in frames]
    want = tlm_desc_auth_tag(frames, auth, epoch)
    return hmac.compare_digest(want, frames[-1][2:8])


def tlm_desc_auth_find_epoch(frames, auth: TlmDescAuth, from_epoch: int = 0,
                             span: int = TLM_AUTH_EPOCH_SPAN) -> int | None:
    """radiant_profile_desc_auth_find_epoch(): the epoch the set was MAC'd under, or
    None.

    Frame 1 carrying a non-zero epoch is verified under exactly that one and
    refused below `from_epoch` (a recording). Frame 1 carrying zero is
    searched forward, from_epoch .. from_epoch + span inclusive. NEVER
    backwards - that is the whole of the replay guard.
    """
    frames = [bytes(f[:RADIANT_TLM_FRAME_LEN]) for f in frames]
    shown = int.from_bytes(frames[1][4:8], "little")
    if shown:
        if shown < from_epoch:
            return None
        return shown if tlm_desc_auth_verify(frames, auth, shown) else None
    for k in range(span + 1):
        epoch = from_epoch + k
        if epoch > 0xFFFFFFFF:
            break
        if tlm_desc_auth_verify(frames, auth, epoch):
            return epoch
    return None


def encode_tlm_descriptor(d: TlmDescriptor,
                          auth: TlmDescAuth | None = None) -> list:
    """The whole descriptor set, as a list of 8-byte frames.

        [0] 0x00                       page number
        [1] (index << 4) | (count - 1) frame index, and how many in the set
        [2..7]                         6 bytes of frame body

    Byte [1] is a FRAME INDEX and not a counter - one of the two documented
    exceptions to the counter invariant of section 4.

    Without `auth`, a transform bit is REFUSED rather than emitted: section 6
    makes the descriptor authentication frame mandatory alongside one, and a
    transform announced without it gets an attacker wrong readings out of
    correctly authenticated packets. Checked before field validation, since
    X_AUTH shrinks the field area.

    With `auth` the set is SEALED: radiant_profile_desc_encode_auth()'s rules (a
    transform bit required, bits 5/4 refused, X_AUTH with sparse refused,
    d.epoch 0 or auth.epoch), frame 1's epoch only when auth.epoch_is_time,
    and the authentication frame last.
    """
    f1_epoch = d.epoch
    if auth is None:
        if d.flags & TLM_FLAG_TRANSFORM_MASK:
            raise ValueError("a transform needs the descriptor authentication "
                             "frame, and that needs a key: pass auth")
    else:
        _tlm_check_transforms(d)
        if d.epoch not in (0, auth.epoch):
            raise ValueError("the descriptor's epoch and the sealing epoch "
                             "disagree")
        f1_epoch = auth.epoch if auth.epoch_is_time else 0
    _tlm_validate(d)

    count = d.frame_count
    if count > RADIANT_TLM_MAX_FRAMES:
        raise ValueError("a descriptor set is at most 16 frames")

    def head(index: int) -> bytes:
        return bytes([PAGE_TLM_DESCRIPTOR, (index << 4) | (count - 1)])

    frames = [
        # Frame 0 - identity and timing.
        head(0) + bytes([
            (d.version << 4) | len(d.fields),
            d.schema_id & 0xFF,
            d.period & 0xFF,
            (d.period >> 8) & 0xFF,
            d.rf_index,
            d.flags,
        ]),
        # Frame 1 - mode and the reserved security space. Four bytes of epoch
        # from the first shipped node: a receiver with no real-time clock gets
        # it from a page the node already sends. Bits 3..0 of byte [3] are the
        # informational-flag extension space, filled by the schedule block's
        # clock-accuracy nibble; a node stating nothing writes the same zeros a
        # pre-block node does.
        head(1) + bytes([
            d.heartbeat_s,
            (d.w_code << 6) | (d.k_code << 4)
            | tlm_sched_clk_nibble(d.clock_accuracy, d.clock_stated),
            f1_epoch & 0xFF,
            (f1_epoch >> 8) & 0xFF,
            (f1_epoch >> 16) & 0xFF,
            (f1_epoch >> 24) & 0xFF,
        ]),
    ]

    base = 2
    if d.schedule is not None:
        frames.append(head(2) + encode_tlm_schedule(
            d.schedule, bool(d.flags & TLM_FLAG_LR_PHY), d.clock_ppm))
        base = 3

    for index, f in enumerate(d.fields):
        frames.append(head(base + index) + bytes([
            f.id,
            f.type,
            # bits 1..0 reserved, must be 0; never set here.
            (0x80 if f.accumulate else 0) | (0x40 if f.signed else 0)
            | (f.width_code << 2),
            f.exponent & 0xFF,
            f.page,
            f.bit_offset,
        ]))

    if auth is not None:
        # The authentication frame, last. Its tag covers every body above,
        # frame 1 as it went on the air, under the REAL epoch.
        frames.append(head(count - 1) + bytes(TLM_AUTH_TAG_LEN))
        frames[-1] = head(count - 1) + tlm_desc_auth_tag(frames, auth)

    return frames


def decode_tlm_descriptor(frames, auth: TlmDescAuth | None = None,
                          from_epoch: int = 0,
                          span: int = TLM_AUTH_EPOCH_SPAN):
    """Turn a complete, in-order frame set back into a schema.

    The Phase E gate: given nothing but eight bytes at a time off the air,
    produce the schema, with no registry lookup and no out-of-band knowledge.

    A transform bit is not an error: the schema decodes WITHOUT A KEY (the
    last frame is then the authentication frame, skipped here), so a receiver
    keeps the node's identity while may_decode_data refuses its data.

    With `auth`, returns (descriptor, epoch): for a set announcing X_CONF or
    X_AUTH the epoch is recovered with tlm_desc_auth_find_epoch() and
    descriptor.authenticated says whether it verified (epoch None if not).
    Passing `auth` is holding the key: the descriptor comes back `keyed`, and
    a set with neither X_CONF nor X_AUTH (wholly plain, or reserved bits
    only) is REFUSED like a failed verification - (descriptor, None),
    authenticated False, may_decode_data False - since a peer without the key
    could otherwise lay a plain schema with the genuine schema id over
    genuine, correctly MAC'd data pages (radiant_profile_desc_rx_take_auth()
    returns -EBADMSG for it). A plain node is decoded without `auth`. A
    refusal is not raised - the schema is still the node's identity.
    Without `auth`, returns the descriptor alone, as it always has.
    """
    frames = [bytes(f[:RADIANT_TLM_FRAME_LEN]) for f in frames]
    n = len(frames)
    if not 2 <= n <= RADIANT_TLM_MAX_FRAMES:
        raise ValueError(f"a descriptor set of {n} frames cannot exist")

    for index, f in enumerate(frames):
        if len(f) != RADIANT_TLM_FRAME_LEN:
            raise ValueError("a descriptor frame is 8 bytes")
        if f[0] != PAGE_TLM_DESCRIPTOR:
            raise ValueError(f"frame {index} is page 0x{f[0]:02X}, not 0x00")
        if f[1] >> 4 != index:
            raise ValueError(f"frame {index} says it is frame {f[1] >> 4}")
        if (f[1] & 0x0F) + 1 != n:
            raise ValueError("the frames disagree about the size of the set")

    version = frames[0][2] >> 4
    n_fields = frames[0][2] & 0x0F
    # A receiver that does not implement the version MUST REJECT THE NODE
    # rather than guess: the version governs the frame layout itself, so every
    # byte read below would be read under the wrong rules.
    if not RADIANT_TLM_VERSION <= version <= RADIANT_TLM_VERSION_LAYOUT_MAX:
        raise ValueError(f"envelope version {version} is not implemented")
    if n_fields == 0x0F:
        raise ValueError("field count 15 is reserved for an extended "
                         "descriptor - a different frame set, not 15 fields")
    # THE SHAPE OF THE SET, DERIVED RATHER THAN ANNOUNCED. Two header frames
    # plus one per field is the set as it was; one extra frame is the schedule
    # frame at index 2, and a transform bit puts the authentication frame
    # last. No presence bit was spent on this: the count byte, field count and
    # flags already say it, and a bit that could disagree with the arithmetic
    # would let a node describe a set it did not send.
    flags = frames[0][7]
    sealed = bool(flags & TLM_FLAG_TRANSFORM_MASK)
    if sealed and flags & TLM_FLAG_X_AUTH and flags & TLM_FLAG_SPARSE:
        # check_transforms()'s malformed case. Reserved bits 5/4 are not
        # malformed: the schema still decodes and may_decode_data refuses.
        raise ValueError("X_AUTH with the sparse flag: no encoder emits it")
    sealed_extra = 1 if sealed else 0
    if n == 2 + n_fields + sealed_extra:
        base = 2
    elif n == 3 + n_fields + sealed_extra:
        base = 3
    else:
        raise ValueError("the field count and the frame count disagree")

    # Bits 3..0 of frame 1 byte [3] are the informational-flag extension space,
    # filled by the clock-accuracy nibble. INFORMATIONAL: they describe the
    # node, not the layout, so a receiver that doesn't care about the clock
    # ignores them - the retrofit this space was reserved to allow.
    clock_stated = bool(frames[1][3] & TLM_SCHED_CLK_STATED)
    clock_accuracy = frames[1][3] & TLM_SCHED_CLK_MASK if clock_stated else 0

    schedule = None
    if base == 3:
        schedule = decode_tlm_schedule(
            frames[2][2:8], bool(frames[0][7] & TLM_FLAG_LR_PHY),
            tlm_sched_clk_ppm(frames[1][3] & 0x0F))

    fields = []
    for index in range(n_fields):
        f = frames[base + index]
        if f[4] & 0x03:
            raise ValueError("the encoding byte's bits 1..0 are reserved")
        fields.append(TlmField(
            id=f[2],
            type=f[3],
            accumulate=bool(f[4] & 0x80),
            signed=bool(f[4] & 0x40),
            width_code=(f[4] >> 2) & 0x0F,
            exponent=f[5] - 256 if f[5] > 127 else f[5],
            page=f[6],
            bit_offset=f[7],
        ))

    d = TlmDescriptor(
        schema_id=frames[0][3],
        period=_rd_le16(frames[0], 4),
        fields=fields,
        version=version,
        rf_index=frames[0][6],
        flags=frames[0][7],
        heartbeat_s=frames[1][2],
        w_code=(frames[1][3] >> 6) & 0x03,
        k_code=(frames[1][3] >> 4) & 0x03,
        epoch=int.from_bytes(frames[1][4:8], "little"),
        clock_stated=clock_stated,
        clock_accuracy=clock_accuracy,
        schedule=schedule,
    )
    _tlm_validate(d, decoding=True)
    if auth is None:
        return d
    d.keyed = True
    if not d.flags & (TLM_FLAG_X_CONF | TLM_FLAG_X_AUTH):
        # Nothing the key can verify: refused, identity kept.
        return d, None
    epoch = tlm_desc_auth_find_epoch(frames, auth, from_epoch, span)
    d.authenticated = epoch is not None
    return d, epoch


class TlmDescriptorRx:
    """Assemble a descriptor set out of frames arriving one per slot, starting
    wherever the receiver joined, in whatever order the air delivered them,
    with holes. Byte [1] carries (index << 4) | (count - 1), enough to
    assemble the set with no ordering assumption and no timer.
    """

    def __init__(self):
        self.frames = {}
        self.count = 0
        self.schema_id = None
        self.frames_fed = 0
        self.resets = 0

    def feed(self, body: bytes) -> bool:
        """Feed one 8-byte payload; anything that is not page 0x00 is ignored.

        Returns True once the set is complete. Restarts when the frame count
        changes or when frame 0 arrives carrying a different schema id: a
        receiver notices a change after reading a SINGLE frame instead of the
        whole set.
        """
        body = bytes(body[:RADIANT_TLM_FRAME_LEN])
        if body[0] != PAGE_TLM_DESCRIPTOR:
            return self.complete

        index = body[1] >> 4
        count = (body[1] & 0x0F) + 1
        if count < 2 or index >= count:
            raise ValueError("a descriptor frame that belongs to no set")

        self.frames_fed += 1
        if self.count and self.count != count:
            self._restart()
        self.count = count

        if index == 0:
            schema_id = body[3]
            if self.schema_id is not None and schema_id != self.schema_id:
                self._restart()
            self.schema_id = schema_id

        self.frames[index] = body
        return self.complete

    def _restart(self) -> None:
        self.frames = {}
        self.schema_id = None
        self.resets += 1

    @property
    def complete(self) -> bool:
        return bool(self.count) and len(self.frames) == self.count

    def take(self, auth: TlmDescAuth | None = None, from_epoch: int = 0,
             span: int = TLM_AUTH_EPOCH_SPAN):
        """Decode the assembled set. With `auth`, returns (descriptor, epoch)
        exactly as decode_tlm_descriptor() does - the verified take."""
        if not self.complete:
            raise ValueError("the descriptor set is incomplete")
        frames = [self.frames[i] for i in range(self.count)]
        if auth is None:
            return decode_tlm_descriptor(frames)
        return decode_tlm_descriptor(frames, auth, from_epoch, span)


# ---------------------------------------------------------------------------
# Data pages 0x01..0x0F
# ---------------------------------------------------------------------------


def encode_tlm_data(d: TlmDescriptor, page: int, counter: int,
                    values: dict) -> bytes:
    """Pack every field the schema places on `page`.

        [0]    page number, 0x01..0x0F
        [1]    event counter: the SLOT index within the epoch, low 8 bits
        [2..7] field area, 48 bits, bit offset 0 = MSB of byte [2]

    `values` is keyed by field id; entries for other pages are ignored and a
    missing one packs as zero. The event counter is the slot index - it
    advances every slot, transmitted or not, descriptor and common slots
    included (docs/radiant-telemetry.md section 6) - not a count of writes or
    of data pages: a counter advancing per write would repeat across a
    master's retransmissions (keystream reuse under a secured channel), and
    one advancing per data page falls behind a receiver that counts time.

    Bytes the schema does not claim come out zero: a later schema may claim
    them, and a receiver mid-change would otherwise read a stale value as real.
    """
    if not PAGE_TLM_DATA_FIRST <= page <= PAGE_TLM_DATA_LAST:
        raise ValueError(f"0x{page:02X} is not a data page")
    area = bytearray(6)
    for f in d.fields:
        if f.page != page:
            continue
        pack_bits(area, d.field_area_bits, f.bit_offset, f.width,
                  values.get(f.id, 0))
    return bytes([page, counter & 0xFF]) + bytes(area)


def decode_tlm_data(d: TlmDescriptor, body: bytes) -> dict:
    """The inverse. Returns {"page", "counter", "values": {id: value}}.

    Signed fields are sign-extended in their own width; unsigned ones are not.
    Raises if a transform bit forbids decoding, loudly: a receiver returning
    zeros would report plaintext-looking numbers off a ciphertext page.
    """
    body = bytes(body[:RADIANT_TLM_FRAME_LEN])
    if not d.may_decode_data:
        raise ValueError("a transform bit this receiver does not implement is "
                         "set; fail closed")
    page = body[0]
    if not PAGE_TLM_DATA_FIRST <= page <= PAGE_TLM_DATA_LAST:
        raise ValueError(f"0x{page:02X} is not a data page")

    values = {}
    for f in d.fields:
        if f.page != page:
            continue
        raw = unpack_bits(body[2:], d.field_area_bits, f.bit_offset, f.width)
        values[f.id] = tlm_sign_extend(raw, f.width) if f.signed else raw
    return {"page": page, "counter": body[1], "values": values}


def tlm_value_si(field: TlmField, raw: int) -> float:
    """value_SI = raw * 10^exp, in the type's canonical unit (section 7).

    The whole of the Matter mapping rule's first line. What follows it -
    matter_value = f_type(value_SI) - is one fixed function per type and lives
    host-side in a bridge that does not exist yet.
    """
    return raw * (10.0 ** field.exponent)


# ---------------------------------------------------------------------------
# The reliable-command pages, section 9 - LAYOUT ONLY
#
# The idempotency rule, the accept window, the tag derivation and the
# exponential backoff on FAILED verifications all need a key and a state
# machine, and both belong to the phase that turns the command path on. What is
# here is the byte order, so that phase does not also get to choose it.
# ---------------------------------------------------------------------------

TLM_TARGET_NODE = 0xFF

TLM_RESULT_OK = 0x00
TLM_RESULT_ALREADY = 0x01
TLM_RESULT_BAD_SEQ = 0x02
TLM_RESULT_BAD_TAG = 0x03
TLM_RESULT_UNKNOWN_CMD = 0x04
TLM_RESULT_BAD_ARG = 0x05
TLM_RESULT_BUSY = 0x06

TLM_CMD_NOP = 0x00
TLM_CMD_SET_BOOL = 0x01
TLM_CMD_SET_LEVEL = 0x02
TLM_CMD_SET_SETPOINT = 0x03
TLM_CMD_SET_MODE = 0x04
TLM_CMD_IDENTIFY = 0x05
TLM_CMD_SEND_DESCRIPTOR = 0x06
TLM_CMD_REPORT_SCHEMA = 0x07


def encode_tlm_command(seq: int, cmd: int, target: int, arg: int,
                       tag: int) -> bytes:
    """Page 0x10. Byte [1] is the sequence number - the counter invariant - and
    the trailing bytes are tag space, which is where a RadiANT page's
    authentication tag must always live."""
    return bytes([PAGE_TLM_COMMAND, _u8(seq), _u8(cmd), _u8(target)]) \
        + _le16(arg) + _le16(tag)


def decode_tlm_command(body: bytes) -> dict:
    return {
        "page": body[0],
        "seq": body[1],
        "cmd": body[2],
        "target": body[3],
        "arg": _rd_le16(body, 4),
        "tag": _rd_le16(body, 6),
    }


def encode_tlm_command_ack(seq: int, result: int, cmd: int, value: int,
                           tag: int) -> bytes:
    """Page 0x11, broadcast back k times."""
    return bytes([PAGE_TLM_COMMAND_ACK, _u8(seq), _u8(result), _u8(cmd)]) \
        + _le16(value) + _le16(tag)


def decode_tlm_command_ack(body: bytes) -> dict:
    return {
        "page": body[0],
        "seq": body[1],
        "result": body[2],
        "cmd": body[3],
        "value": _rd_le16(body, 4),
        "tag": _rd_le16(body, 6),
    }


# ---------------------------------------------------------------------------
# The sync-handoff page, section 12 - mirror of src/profiles/radiant_profile_handoff.c
#
# The one page a NODE does not send: a receiver already tracking a node
# broadcasts it so a second receiver (or the same one after reboot) can
# configure a channel and skip the wildcard sweep.
#
# Two frames under one page number: page/counter bytes are fixed by section
# 4's positional invariants, byte [7] is tag space, and identity plus period
# alone leaves only one spare bit - the reason for the second frame.
#
# NO EPOCH FIELD, deliberately: for a hostless node the epoch is the boot
# counter, and broadcasting it in the clear would fingerprint the device and
# defeat per-boot device-number rotation. All 64 bits are assigned, with no
# space for one to sneak in later.
# ---------------------------------------------------------------------------

PAGE_TLM_SYNC_HANDOFF = 0x12

TLM_HANDOFF_FRAMES = 2
TLM_HANDOFF_AREA_BITS = 32       # bytes [3..6]; [7] is tag space

# Slot phase is a FRACTION of the node's own period, in period/8192 units,
# rather than a count of 1/32768 s. That is self-scaling: round-trip error is at
# most period/16384 counts - 15 us at the 4 Hz ANT+ period, 122 us at the
# longest period the field can express - so it is inside the guard window at
# both ends of the range.
TLM_HANDOFF_PHASE_DEN = 8192
TLM_HANDOFF_PHASE_MAX = TLM_HANDOFF_PHASE_DEN - 1

# Clock accuracy: the ceiling on the node's clock error in ppm. BLE's ladder,
# adopted rather than invented, spans the range that matters, RC-oscillator
# coin-cell to crystal - a second ladder meaning the same thing would be a
# pure interoperability cost.
#
# Code 0 is both the worst case and the value to send when accuracy is
# unknown: on no evidence, the worst case is the only safe answer.
TLM_CLK_UNKNOWN = 0
TLM_CLK_250PPM = 1
TLM_CLK_150PPM = 2
TLM_CLK_100PPM = 3
TLM_CLK_75PPM = 4
TLM_CLK_50PPM = 5
TLM_CLK_30PPM = 6
TLM_CLK_20PPM = 7

TLM_CLK_PPM_CEILING = {
    TLM_CLK_UNKNOWN: 500,
    TLM_CLK_250PPM: 250,
    TLM_CLK_150PPM: 150,
    TLM_CLK_100PPM: 100,
    TLM_CLK_75PPM: 75,
    TLM_CLK_50PPM: 50,
    TLM_CLK_30PPM: 30,
    TLM_CLK_20PPM: 20,
}


def tlm_clock_ppm(code: int) -> int:
    """The ppm ceiling a clock-accuracy code promises. Never narrower than the
    code says: a receiver sizing a window on this must round outward."""
    if code not in TLM_CLK_PPM_CEILING:
        raise ValueError(f"clock accuracy code {code} is not 0..7")
    return TLM_CLK_PPM_CEILING[code]


def tlm_handoff_phase_encode(phase_counts: int, period: int) -> int:
    """Counts from the carrying frame's t_sync to the node's next slot, as a
    period/8192 fraction.

    `phase_counts` is reduced modulo the period here rather than refused: it is
    a phase, and a caller that measured across a slot boundary is not wrong, it
    is one period out.
    """
    if not 1 <= period <= 65535:
        raise ValueError("a handoff needs a real period; 0 is asynchronous and "
                         "an asynchronous node has no slot to hand over")
    if phase_counts < 0:
        raise ValueError("a slot phase is measured forward from the carrying "
                         "frame and is never negative")
    phase_counts %= period
    code = (phase_counts * TLM_HANDOFF_PHASE_DEN + period // 2) // period
    return min(code, TLM_HANDOFF_PHASE_MAX)


def tlm_handoff_phase_counts(phase_code: int, period: int) -> int:
    """The inverse: 32768 Hz counts from the carrying frame's t_sync."""
    if not 0 <= phase_code <= TLM_HANDOFF_PHASE_MAX:
        raise ValueError(f"phase code {phase_code} is not 0..8191")
    return ((phase_code * period) + TLM_HANDOFF_PHASE_DEN // 2) \
        // TLM_HANDOFF_PHASE_DEN


@dataclasses.dataclass
class TlmHandoff:
    """Everything a second receiver needs to open a tracked channel, and
    nothing else. The absent field is the epoch; see section 12."""

    device_number: int
    device_type: int          # 1..127; the pairing bit is not handed over
    trans_type: int
    period: int               # counts of 1/32768 s
    phase: int = 0            # 0..8191, units of period/8192, from frame 1
    clock_accuracy: int = TLM_CLK_UNKNOWN
    counter: int = 0          # byte [1], the counter invariant


def _tlm_handoff_validate(h: TlmHandoff) -> None:
    if not 0 <= h.device_number <= 0xFFFF:
        raise ValueError("device number is a u16")
    if not 1 <= h.device_type <= 127:
        raise ValueError("device type is 1..127; the MSB of the device type "
                         "field is the pairing bit and is not handed over")
    if not 0 <= h.trans_type <= 0xFF:
        raise ValueError("transmission type is a u8")
    if not 1 <= h.period <= 0xFFFF:
        raise ValueError("a handoff needs a real period; 0 is asynchronous and "
                         "an asynchronous node has no slot to hand over")
    if not 0 <= h.phase <= TLM_HANDOFF_PHASE_MAX:
        raise ValueError("slot phase is 0..8191 units of period/8192")
    if not 0 <= h.clock_accuracy <= 7:
        raise ValueError("clock accuracy is a 3-bit code")
    if not 0 <= h.counter <= 0xFF:
        raise ValueError("the handoff counter is a u8")


def _tlm_handoff_head(index: int, counter: int) -> bytes:
    return bytes([PAGE_TLM_SYNC_HANDOFF, _u8(counter),
                  (index << 4) | (TLM_HANDOFF_FRAMES - 1)])


def encode_tlm_handoff(h: TlmHandoff) -> list:
    """The whole handoff set, as a list of 2 eight-byte frames.

        [0] 0x12                        page number
        [1] handoff counter             the section 4 counter invariant
        [2] (index << 4) | (count - 1)  frame index; moved to [2] so that [1]
                                        can stay a counter and this page needs
                                        no third exception to that invariant
        [3..6] 32-bit field area, MSB-first, exactly as section 6 packs a
               descriptor field area
        [7] tag space; zero when no transform is in use

    Frame 0 is WHO and is timeless. Frame 1 is WHEN and is self-dating: its
    phase is measured from its own t_sync, so the two frames need not be
    adjacent and need not arrive in order.
    """
    _tlm_handoff_validate(h)

    who = bytearray(TLM_HANDOFF_AREA_BITS // 8)
    pack_bits(who, TLM_HANDOFF_AREA_BITS, 0, 16, h.device_number)
    pack_bits(who, TLM_HANDOFF_AREA_BITS, 16, 7, h.device_type)
    pack_bits(who, TLM_HANDOFF_AREA_BITS, 23, 8, h.trans_type)
    # bit 31 is reserved, must be 0, and this expression never sets it.

    when = bytearray(TLM_HANDOFF_AREA_BITS // 8)
    pack_bits(when, TLM_HANDOFF_AREA_BITS, 0, 16, h.period)
    pack_bits(when, TLM_HANDOFF_AREA_BITS, 16, 13, h.phase)
    pack_bits(when, TLM_HANDOFF_AREA_BITS, 29, 3, h.clock_accuracy)

    # The trailing zero is byte [7], tag space. Not padding: the second
    # positional invariant of section 4 says an authentication tag lives at the
    # end of a RadiANT page and nowhere else, so no field may be placed there.
    return [_tlm_handoff_head(0, h.counter) + bytes(who) + b"\x00",
            _tlm_handoff_head(1, h.counter) + bytes(when) + b"\x00"]


def tlm_handoff_frame_index(frame: bytes):
    """(index, count) from byte [2], or None if this is not a handoff frame."""
    if len(frame) < RADIANT_TLM_FRAME_LEN or frame[0] != PAGE_TLM_SYNC_HANDOFF:
        return None
    return (frame[2] >> 4) & 0x0F, (frame[2] & 0x0F) + 1


def decode_tlm_handoff(frames) -> TlmHandoff:
    """Turn a complete handoff set back into the parameters of a channel.

    Order-insensitive on purpose: frame 0 carries no time and frame 1 carries
    its own, so a receiver that hears them out of order or a rotation apart has
    lost nothing but the wait.
    """
    frames = [bytes(f[:RADIANT_TLM_FRAME_LEN]) for f in frames]
    by_index = {}
    for frame in frames:
        if len(frame) != RADIANT_TLM_FRAME_LEN:
            raise ValueError("a handoff frame is 8 bytes")
        head = tlm_handoff_frame_index(frame)
        if head is None:
            raise ValueError(f"page 0x{frame[0]:02X} is not the handoff page")
        index, count = head
        if count != TLM_HANDOFF_FRAMES:
            raise ValueError(f"a v1 handoff set is {TLM_HANDOFF_FRAMES} frames, "
                             f"not {count}")
        if index >= TLM_HANDOFF_FRAMES:
            raise ValueError(f"frame index {index} is outside a {count}-frame set")
        by_index[index] = frame

    missing = [i for i in range(TLM_HANDOFF_FRAMES) if i not in by_index]
    if missing:
        raise ValueError(f"handoff set is missing frame(s) {missing}")

    counters = {by_index[i][1] for i in range(TLM_HANDOFF_FRAMES)}
    if len(counters) != 1:
        raise ValueError("the two frames carry different counters and are "
                         "therefore two different handoffs")

    who = by_index[0][3:7]
    when = by_index[1][3:7]

    reserved = unpack_bits(who, TLM_HANDOFF_AREA_BITS, 31, 1)
    if reserved:
        raise ValueError("frame 0 bit 31 is reserved and must be 0")
    for index in range(TLM_HANDOFF_FRAMES):
        if by_index[index][7] != 0:
            raise ValueError(f"frame {index} byte [7] is tag space and no "
                             f"transform is in use, so it must be 0")

    h = TlmHandoff(
        device_number=unpack_bits(who, TLM_HANDOFF_AREA_BITS, 0, 16),
        device_type=unpack_bits(who, TLM_HANDOFF_AREA_BITS, 16, 7),
        trans_type=unpack_bits(who, TLM_HANDOFF_AREA_BITS, 23, 8),
        period=unpack_bits(when, TLM_HANDOFF_AREA_BITS, 0, 16),
        phase=unpack_bits(when, TLM_HANDOFF_AREA_BITS, 16, 13),
        clock_accuracy=unpack_bits(when, TLM_HANDOFF_AREA_BITS, 29, 3),
        counter=by_index[0][1],
    )
    _tlm_handoff_validate(h)
    return h


def tlm_handoff_next_slot(h: TlmHandoff, t_carrier_counts: int) -> int:
    """The node's next slot, on the RECIPIENT's clock.

    `t_carrier_counts` is the t_sync at which the recipient heard frame 1, in
    its own 32768 Hz counts. Nothing absolute crosses the air: the phase is
    relative to that frame alone, because two receivers share no time base.
    """
    return t_carrier_counts + tlm_handoff_phase_counts(h.phase, h.period)


# ---------------------------------------------------------------------------
# Adaptive frequency, page 0x13 - mirror of src/profiles/radiant_profile_freq.c
#
# The characterised ~0.4% loss floor on this bench is collision with Wi-Fi
# channel 11 over 2457 MHz. A node leaves, once, to a quiet index, and stays,
# announcing the move on a countdown first so every receiver retunes together.
#
# Candidate set is BLE's advertising channels (2402/2426/2480 MHz, in the gaps
# between the three non-overlapping Wi-Fi channels) - defaults for the
# selector and for a receiver reacquiring a lost off-57 node, not a hard
# restriction (descriptor frame 0 byte [6] carries a full 0..124 index).
#
# Discovery never moves: the search sweep stays 1 M on RF 57 forever, so the
# move is announced on a page a receiver already hears rather than found by
# tuning around. See docs/decisions.md#adr-0012.
# ---------------------------------------------------------------------------

PAGE_TLM_FREQ_MOVE = 0x13

TLM_FREQ_RF_HOME = RADIANT_TLM_RF_INDEX_DEFAULT
TLM_FREQ_RF_LOW = 2             # 2402 MHz
TLM_FREQ_RF_MID = 26            # 2426 MHz
TLM_FREQ_RF_HIGH = 80           # 2480 MHz
TLM_FREQ_DEFAULTS = (TLM_FREQ_RF_LOW, TLM_FREQ_RF_MID, TLM_FREQ_RF_HIGH)

# One unit of the countdown field, in transmitted messages, and the interval
# between announcements. One constant and not two: a countdown quantised more
# finely than the announcements carrying it would name instants no announcement
# can land on.
TLM_FREQ_UNIT = 8
TLM_FREQ_ANNOUNCE_EVERY = TLM_FREQ_UNIT
TLM_FREQ_COUNTDOWN_MAX = 0xFF

# K, in transmitted messages: ~16 s at 4 Hz and eight announcements.
TLM_FREQ_K_DEFAULT = 64
TLM_FREQ_K_MAX = TLM_FREQ_COUNTDOWN_MAX * TLM_FREQ_UNIT

# How much quieter a candidate must be before a move is worth announcing. A
# margin rather than "better", because two indices within a decibel of each
# other trade places as the room changes and a node that re-announced every time
# would be hopping slowly rather than adapting.
TLM_FREQ_MARGIN_DB = 6

# Minutes-scale, as a structural refusal, not advice: rechoosing faster than a
# receiver can follow is declined with arithmetic elsewhere.
TLM_FREQ_MIN_MOVE_S = 300


def encode_tlm_freq_move(target: int, countdown: int) -> bytes:
    """The announcement, as a one-frame set.

        [0]    0x13
        [1]    0x00 = (0 << 4) | (1 - 1)
        [2]    target RF index, 0..124
        [3]    countdown, in units of TLM_FREQ_UNIT transmitted messages, 1..255
        [4..7] reserved, must be zero
    """
    if not 0 <= target <= RADIANT_TLM_RF_INDEX_MAX:
        raise ValueError(f"rf index {target} is outside 0..{RADIANT_TLM_RF_INDEX_MAX}")
    if not 1 <= countdown <= TLM_FREQ_COUNTDOWN_MAX:
        raise ValueError("a countdown of zero names no message at all")
    return bytes([PAGE_TLM_FREQ_MOVE, 0x00, target, countdown, 0, 0, 0, 0])


def decode_tlm_freq_move(payload: bytes) -> dict:
    """The inverse.

    FAILS CLOSED on a reserved byte - the opposite of a descriptor information
    flag, and right here: these bytes tell a receiver where to point its
    radio, so an unrecognised field is not something to ignore.
    """
    if len(payload) != 8:
        raise ValueError("a frequency-move page is eight bytes")
    if payload[0] != PAGE_TLM_FREQ_MOVE:
        raise ValueError(f"page 0x{payload[0]:02X} is not the frequency-move page")
    if payload[1] != 0x00:
        raise ValueError("the frequency-move page is a one-frame set")
    if payload[2] > RADIANT_TLM_RF_INDEX_MAX:
        raise ValueError(f"rf index {payload[2]} is out of range")
    if payload[3] == 0:
        raise ValueError("a countdown of zero names no message at all")
    if any(payload[4:]):
        raise ValueError("reserved bytes [4..7] must be zero")
    return {
        "page": PAGE_TLM_FREQ_MOVE,
        "target": payload[2],
        "countdown": payload[3],
        "messages": payload[3] * TLM_FREQ_UNIT,
    }


def tlm_freq_countdown(move_at: int, msgs_after_this: int) -> tuple:
    """One announcement's countdown, and the target it re-anchors to.

    The node MOVES ITS OWN TARGET TO WHAT IT JUST SAID, every time it says
    anything, so every receiver that heard the latest copy computes the
    identical message and one holding an older copy is at most TLM_FREQ_UNIT - 1
    messages early - losing the tail of the old channel rather than the head of
    the new one. Rounded up, since rounding down would shorten the countdown
    each time.

    Returns (countdown, move_at). Mirrors countdown_now() in radiant_profile_freq.c.
    """
    remaining = max(0, move_at - msgs_after_this)
    c = max(1, -(-remaining // TLM_FREQ_UNIT))
    c = min(c, TLM_FREQ_COUNTDOWN_MAX)
    return c, msgs_after_this + c * TLM_FREQ_UNIT


def tlm_freq_select(incumbent: int, evidence: dict) -> int | None:
    """Rank candidates from channel-quality evidence.

    `evidence` maps rf_index -> (busy_dbm, floor_dbm), where busy_dbm is the
    map's maximum over per-dwell MEANS - a whole dwell that averaged loud is a
    transmitter that lives there, where one loud sample is a burst a 250 ms
    period usually steps around. An index absent from the dict is NOT MEASURED,
    a different fact from measured-and-loud.

    Returns the chosen index, or None for "stay where you are", including when
    the incumbent has no measurement - a quiet candidate isn't evidence that
    here is loud.

    The tie-breaks are part of the contract, not an implementation detail: two
    receivers given the same evidence must recommend the same index or a node
    takes whichever asked last.
    """
    here = evidence.get(incumbent)
    if here is None:
        return None
    best = None
    for rf, (busy, floor) in sorted(evidence.items()):
        if rf == incumbent:
            continue
        if busy + TLM_FREQ_MARGIN_DB > here[0]:
            continue
        if best is None or (busy, floor, rf) < best[1]:
            best = (rf, (busy, floor, rf))
    return None if best is None else best[0]


def tlm_freq_reacquire_order(last_target: int | None = None) -> list:
    """Where a receiver that lost an off-57 node should look, in order.

    The last announced target, then the defaults, then RF 57 - deduplicated, at
    most five entries. THIS IS NOT A SWEEP AND MUST NOT BECOME ONE: it is a
    bounded retry over named indices and it does not touch the search sweep's
    "certain within one sweep" guarantee, which is a statement about RF 57.
    """
    order = []
    for rf in ((last_target,) if last_target is not None else ()) + \
            TLM_FREQ_DEFAULTS + (TLM_FREQ_RF_HOME,):
        if rf not in order:
            order.append(rf)
    return order


# ---------------------------------------------------------------------------
# The page scheduler - mirror of src/profiles/radiant_profile_sched.c
#
# Which page goes in the next message slot, nothing else - no microsecond, no
# radio; a master calls next() to fill the body it's about to transmit.
#
# The slot-insertion seam: this engine runs for device type 0x60, and the
# ANT+ compatibility work needs the same interleave for 0x78/0x0B with its own
# beacon/attestation pages inserted - so that work is a CLIENT of this engine,
# not a second implementation. A client gets first refusal on any slot the
# rotation would fill with a data page (or, on a sparse node, any silent slot)
# - never message 119, 120, or a descriptor frame, since those ARE the cadence
# rule.
# ---------------------------------------------------------------------------

SLOT_IDLE = "idle"
SLOT_DESCRIPTOR = "descriptor"
SLOT_DATA = "data"
SLOT_COMMON_80 = "common80"
SLOT_COMMON_81 = "common81"
SLOT_COMMON_82 = "common82"
SLOT_CLIENT = "client"


class TlmPageScheduler:
    """The 119/120/121 interleave, the descriptor burst and the sparse rule.

    `builders` is a dict of callables:
        data_page(page, counter) -> 8 bytes or None
        common_80() / common_81() / common_82() -> 8 bytes or None
    A missing or None builder means the node does not emit that page.
    Suppressing page 82 outright is not an omission: it is the privacy rule of
    section 6, and the mitigation that matters most for a node whose whole
    payload is a stable identity.
    """

    def __init__(self, descriptor: TlmDescriptor | None, builders: dict,
                 common_82_every: int = 0, client=None,
                 auth: TlmDescAuth | None = None):
        self.desc = descriptor
        self.builders = builders
        self.common_82_every = common_82_every
        self.client = client

        # `auth` seals the set (radiant_profile_sched_init_auth()); reseal() re-tags
        # it for a new epoch.
        if auth is not None and descriptor is None:
            raise ValueError("a family with no descriptor has nothing to seal")
        self.frames = (encode_tlm_descriptor(descriptor, auth)
                       if descriptor is not None else [])
        self.pages = descriptor.data_pages if descriptor is not None else []
        self.page_cursor = 0

        self.m = 0
        self.counter = 0
        self.burst = False
        self.burst_index = 0
        self.data_since_82 = 0

        self.sparse = bool(descriptor is not None
                           and descriptor.flags & TLM_FLAG_SPARSE)
        self.hb_slots = 0
        if self.sparse and descriptor.period:
            # Slot-aligned sparse: the node keeps its period configured, so the
            # transmissions it does make land on a predictable phase.
            self.hb_slots = max(
                1, (descriptor.heartbeat_s * 32768) // descriptor.period)
        self.since_hb = 0
        # A sparse node expresses "send the schema first" as a pending
        # heartbeat, not a burst - starting the burst directly would fire a
        # second heartbeat two slots later.
        self.hb_pending = self.sparse
        self.want_82 = False
        self.event_page = None
        self.event_left = 0

    # -- the seam ---------------------------------------------------------
    def set_client(self, client) -> None:
        self.client = client

    def _offer(self, m: int):
        if self.client is None:
            return None
        return self.client(m)

    # -- the node's own controls -----------------------------------------
    def request_descriptor(self) -> None:
        """Send the whole set starting at the next slot: a schema change, or
        command 0x06, or a heartbeat."""
        if self.frames:
            self.burst = True
            self.burst_index = 0

    def reseal(self, auth: TlmDescAuth) -> None:
        """radiant_profile_sched_reseal(): re-tag a sealed set for a new epoch.

        Refuses a set that was not sealed and a re-encode of a different
        size (a schema change, which is a new scheduler's job). A burst in
        progress restarts from frame 0, so no receiver assembles a set that
        mixes the two epochs.
        """
        if (self.desc is None or not self.frames
                or not self.desc.flags & TLM_FLAG_TRANSFORM_MASK):
            raise ValueError("not a sealed set: nothing to reseal")
        frames = encode_tlm_descriptor(self.desc, auth)
        if len(frames) != len(self.frames):
            raise ValueError("a reseal that changes the frame count is a "
                             "schema change")
        self.frames = frames
        if self.burst:
            self.burst_index = 0

    def post_event(self, page: int) -> None:
        """A sparse node has something to say; k repeats, one per slot."""
        if not self.sparse:
            raise ValueError("only a sparse node posts events")
        self.event_page = page
        self.event_left = TLM_REPEATS[self.desc.k_code]

    def post_heartbeat(self) -> None:
        self.hb_pending = True

    # -- the engine -------------------------------------------------------
    def next(self):
        """Returns (kind, body). body is None for SLOT_IDLE.

        One call is one slot, and the counter advances on every call -
        descriptor, common, client and idle slots alike - so a data page's
        byte [1] is the slot index (radiant_profile_sched_next_at() does the same).
        """
        m = self.m
        if self.sparse:
            self.m += 1
            result = self._next_sparse(m)
        else:
            self.m = (m + 1) % RADIANT_TLM_CYCLE
            result = self._next_periodic(m)
        self.counter = (self.counter + 1) % U8_WRAP
        return result

    def _take_descriptor(self):
        body = self.frames[self.burst_index]
        self.burst_index += 1
        if self.burst_index >= len(self.frames):
            self.burst = False
            self.burst_index = 0
        return SLOT_DESCRIPTOR, body

    def _take_data(self, page: int):
        builder = self.builders.get("data_page")
        if builder is None:
            return SLOT_IDLE, None
        # This slot's index; next() advances it whatever the slot carries.
        body = builder(page, self.counter)
        if body is None:
            return SLOT_IDLE, None
        return SLOT_DATA, body

    def _take_rotation(self):
        if not self.pages:
            # A node with no fields at all - an asset tag is the envelope with
            # everything turned off - has nothing to rotate.
            return SLOT_IDLE, None
        page = self.pages[self.page_cursor]
        self.page_cursor = (self.page_cursor + 1) % len(self.pages)
        return self._take_data(page)

    def _page_82_due(self) -> bool:
        if not self.common_82_every or not self.builders.get("common_82"):
            return False
        self.data_since_82 += 1
        if self.data_since_82 < self.common_82_every:
            return False
        self.data_since_82 = 0
        return True

    def _common(self, key, kind):
        builder = self.builders.get(key)
        if builder is None:
            return None
        body = builder()
        return None if body is None else (kind, body)

    def _next_periodic(self, m: int):
        if m == RADIANT_TLM_SLOT_PAGE_80:
            got = self._common("common_80", SLOT_COMMON_80)
            if got:
                return got
        if m == RADIANT_TLM_SLOT_PAGE_81:
            got = self._common("common_81", SLOT_COMMON_81)
            if got:
                return got

        if m == 0 and self.frames:
            self.burst = True
            self.burst_index = 0
        if self.burst:
            return self._take_descriptor()

        claimed = self._offer(m)
        if claimed is not None:
            return SLOT_CLIENT, claimed

        if self._page_82_due():
            got = self._common("common_82", SLOT_COMMON_82)
            if got:
                return got

        return self._take_rotation()

    def _next_sparse(self, m: int):
        # The 121-message interleave is useless to a node that sends forty
        # messages a day, so section 8 replaces it: the whole descriptor set
        # rides every heartbeat, and nothing else is periodic.
        if not self.burst:
            self.since_hb += 1
            if self.hb_pending or (self.hb_slots
                                   and self.since_hb >= self.hb_slots):
                self.hb_pending = False
                self.since_hb = 0
                if self.frames:
                    self.burst = True
                    self.burst_index = 0
                self.want_82 = self.builders.get("common_82") is not None

        if self.burst:
            return self._take_descriptor()

        if self.want_82:
            self.want_82 = False
            got = self._common("common_82", SLOT_COMMON_82)
            if got:
                return got

        if self.event_left:
            self.event_left -= 1
            return self._take_data(self.event_page)

        # On a sparse node the silence is where the free slots are, so that is
        # what the client is offered.
        claimed = self._offer(m)
        if claimed is not None:
            return SLOT_CLIENT, claimed

        return SLOT_IDLE, None


# ---------------------------------------------------------------------------
# Dispatch
# ---------------------------------------------------------------------------

_PAGE_DECODERS = {
    PAGE_POWER_STANDARD: decode_power_std,
    PAGE_POWER_WHEEL_TORQUE: decode_power_torque,
    PAGE_POWER_CRANK_TORQUE: decode_power_torque,
    PAGE_POWER_TORQUE_FREQ: decode_power_torque_freq,
    PAGE_COMMON_MANUFACTURER: decode_common_80,
    PAGE_COMMON_PRODUCT: decode_common_81,
    PAGE_COMMON_BATTERY: decode_common_82,
    PAGE_COMMON_SUBFIELD: decode_common_84,
}


def decode_hr(payload: bytes) -> dict:
    """One heart-rate payload, with byte 0's toggle bit taken off first.

    Every page on device type 0x78 carries the page-change toggle in bit 7,
    including the common pages, so a decoder that dispatched on the raw byte
    would see each page under two different numbers and find neither.
    """
    number = payload[0] & HR_PAGE_NUMBER_MASK
    toggle = bool(payload[0] & HR_PAGE_TOGGLE)

    decoder = _HR_DECODERS.get(number)
    if decoder is not None:
        return decoder(payload)

    decoder = _PAGE_DECODERS.get(number)
    if decoder is not None:
        result = decoder(bytes([number]) + payload[1:])
        result["toggle"] = toggle
        return result

    return {"page": number, "toggle": toggle, "raw": bytes(payload)}


# ---------------------------------------------------------------------------
# Bike Lights (0x23 broadcast, 0x24 shared) - mirror of radiant_profile_light.c
# ---------------------------------------------------------------------------
# ANT+ Bike Lights Rev 2.0 (D00001621, deprecated "as is"), sections 6-7, and
# three Garmin units on air (tools/vectors/varia-light-onair.antcap). Every
# codec works on the BROADCAST layout (byte 0 page, byte 1 light index); the
# shared channel swaps the two (lgt_to_shared / lgt_from_shared). Field names
# are the C struct members'; decode_* returns them with "page", and
# encode_lgt_page(d) re-encodes any decoded light page byte for byte.

LGT_DEVICE_TYPE = 0x23
LGT_SHARED_DEVICE_TYPE = 0x24
LGT_PERIOD = 4084           # ~8.02 Hz; measured 4084 on all three units
LGT_PERIODS = (LGT_PERIOD,)
LGT_RF_FREQ = 57
LGT_TRANS_TYPE = 0x05
LGT_SHARED_TT_LSN = 0x06

PAGE_LGT_STATE = 0x01
PAGE_LGT_CAPS = 0x02
PAGE_LGT_SUB_STATE = 0x03
PAGE_LGT_SUB_CAPS = 0x04
PAGE_LGT_MODE = 0x05
PAGE_LGT_SUB_MODES = 0x06
PAGE_LGT_UNDOCUMENTED_9 = 0x09  # RearVue 820, on request; pages 7-15 reserved
PAGE_LGT_MFR = 0x10
PAGE_LGT_PRODUCT = 0x11
PAGE_LGT_MAIN_ID = 0x12
PAGE_LGT_SUPPLEMENT = 0x13
PAGE_LGT_DISCONNECT = 0x20
PAGE_LGT_CONNECT = 0x21
PAGE_LGT_SETTINGS = 0x22
PAGE_LGT_DECIMATION = 0x23

LGT_INDEX_MAIN = 1
LGT_INDEX_MAX = 63
LGT_INDEX_NO_CHANGE = 0xFF

LGT_TYPE = {0: "headlight", 2: "taillight", 3: "signal (configurable)",
            4: "signal left", 5: "signal right", 7: "other"}
LGT_BATTERY = {1: "new", 2: "good", 3: "ok", 4: "low", 5: "critical",
               6: "charging", 7: "invalid"}
LGT_MODE_STANDARD_LAST = 14
LGT_MODE_CUSTOM_FIRST = 48
LGT_MODE_CUSTOM_LAST = 63
LGT_INTENSITY_BRAKE = 0xFD
LGT_INTENSITY_AUTO = 0xFE
LGT_INTENSITY_INVALID = 0xFF
LGT_SEQ_UNINIT = 0xFF
LGT_FOCUS_NONE = 0xFF
LGT_PATTERN_STEADY, LGT_PATTERN_RANDOM, LGT_PATTERN_DEFINED = 0, 1, 2
LGT_LEVEL_OFF, LGT_LEVEL_LOW, LGT_LEVEL_MED, LGT_LEVEL_HIGH = 0, 1, 2, 3
LGT_SEGMENTS = 12
LGT_CONNECT_STATE = {0: "keep", 1: "off", 2: "flashing", 3: "steady"}
LGT_BEAM_KEEP, LGT_BEAM_OFF, LGT_BEAM_LOW, LGT_BEAM_HIGH = 0, 1, 2, 3
LGT_CMD_TYPE_ANY = 15


def lgt_mode_defined(mode: int) -> bool:
    return (0 <= mode <= LGT_MODE_STANDARD_LAST
            or LGT_MODE_CUSTOM_FIRST <= mode <= LGT_MODE_CUSTOM_LAST)


def _lgt_index(i: int) -> None:
    if not 0 <= i <= LGT_INDEX_MAX:
        raise ValueError(f"light index {i}")


def _lgt_range(name: str, v: int, hi: int, lo: int = 0) -> None:
    if not lo <= v <= hi:
        raise ValueError(f"{name} {v}")


def _lgt_type(light_type: int) -> None:
    # Table 7-5: 1 and 6 are reserved, "do not use".
    if not 0 <= light_type <= 7 or light_type in (1, 6):
        raise ValueError(f"light type {light_type}")


def encode_lgt_state(light_index: int, light_type: int, battery: int, mode: int, *,
                     radar_supported: bool = False, n_sublights: int = 0,
                     seq: int = LGT_SEQ_UNINIT, beam_focus: int = LGT_FOCUS_NONE,
                     high_beam: bool = False, intensity: int = LGT_INTENSITY_INVALID,
                     byte3_reserved: int = 0, byte2_bit0: int = 0,
                     byte6_bit0: int = 0) -> bytes:
    _lgt_index(light_index)
    _lgt_type(light_type)
    _lgt_range("battery", battery, 7, 1)     # 0 reserved (Table 7-6)
    _lgt_range("sub-lights", n_sublights, 4)
    _lgt_range("seq", seq, 0xFF)
    if beam_focus > 100 and beam_focus != LGT_FOCUS_NONE:
        raise ValueError(f"beam focus {beam_focus}")
    _lgt_range("byte 3 reserved", byte3_reserved, 0x1F)
    _lgt_range("byte 2 bit 0", byte2_bit0, 1)
    _lgt_range("byte 6 bit 0", byte6_bit0, 1)
    if not lgt_mode_defined(mode):
        raise ValueError(f"reserved mode {mode}")
    if 100 < intensity < LGT_INTENSITY_BRAKE or not 0 <= intensity <= 0xFF:
        raise ValueError(f"intensity {intensity}")
    return bytes([PAGE_LGT_STATE, light_index,
                  byte2_bit0 | (0x02 if radar_supported else 0) | (light_type << 2)
                  | (battery << 5),
                  n_sublights | (byte3_reserved << 3), seq, beam_focus,
                  byte6_bit0 | (0x02 if high_beam else 0) | (mode << 2), intensity])


def decode_lgt_state(p: bytes) -> dict:
    return {"page": PAGE_LGT_STATE, "light_index": p[1],
            "byte2_bit0": p[2] & 1, "radar_supported": bool(p[2] & 0x02),
            "light_type": (p[2] >> 2) & 7, "battery": p[2] >> 5,
            "n_sublights": p[3] & 7, "byte3_reserved": p[3] >> 3, "seq": p[4],
            "beam_focus": p[5], "byte6_bit0": p[6] & 1,
            "high_beam": bool(p[6] & 0x02), "mode": p[6] >> 2, "intensity": p[7]}


def _lgt_modes_bytes(std_modes: int, modes_reserved: int, sync_brake: bool):
    if std_modes & 0x8001 or not 0 <= std_modes <= 0xFFFF:
        raise ValueError(f"standard mode mask {std_modes:#x}")
    _lgt_range("modes reserved", modes_reserved, 1)
    return [(std_modes & 0xFE) | modes_reserved,
            ((std_modes >> 8) & 0x7F) | (0x80 if sync_brake else 0)]


def _lgt_props(auto_intensity: bool, beam: bool, n_modes: int) -> int:
    _lgt_range("modes", n_modes, 63)
    return (1 if auto_intensity else 0) | (0x02 if beam else 0) | (n_modes << 2)


def encode_lgt_caps(light_index: int, *, auto_intensity: bool = False,
                    beam: bool = False, n_modes: int = 0,
                    battery_capacity: int = 0xFF, n_secondaries: int = 4,
                    focus_incapable: bool = False, intensity_capable: bool = False,
                    std_modes: int = 0, sync_brake: bool = False,
                    light_types: int = 0, modes_reserved: int = 0) -> bytes:
    _lgt_index(light_index)
    _lgt_range("secondaries", n_secondaries, 63, 4)  # 7.5.2: at least 4
    return bytes([PAGE_LGT_CAPS, light_index,
                  _lgt_props(auto_intensity, beam, n_modes), battery_capacity,
                  n_secondaries | (0x40 if focus_incapable else 0)
                  | (0x80 if intensity_capable else 0)]
                 + _lgt_modes_bytes(std_modes, modes_reserved, sync_brake)
                 + [light_types])


def _lgt_decode_modes(p: bytes) -> dict:
    return {"modes_reserved": p[5] & 1,
            "std_modes": (p[5] & 0xFE) | ((p[6] & 0x7F) << 8),
            "sync_brake": bool(p[6] & 0x80), "light_types": p[7]}


def decode_lgt_caps(p: bytes) -> dict:
    d = {"page": PAGE_LGT_CAPS, "light_index": p[1],
         "auto_intensity": bool(p[2] & 1), "beam": bool(p[2] & 2),
         "n_modes": p[2] >> 2, "battery_capacity": p[3],
         # Table 7-8 says 4 bits with a range of 4-63; the RearVue's 0x57 needs
         # six. Decoded as bits 0-5 (docs/device-profiles.md 3.21).
         "n_secondaries": p[4] & 0x3F, "focus_incapable": bool(p[4] & 0x40),
         "intensity_capable": bool(p[4] & 0x80)}
    d.update(_lgt_decode_modes(p))
    return d


def _lgt_sub_check(s: dict) -> None:
    _lgt_type(s["light_type"])
    if not lgt_mode_defined(s["mode"]):
        raise ValueError(f"sub-light mode {s['mode']}")
    if not (0 <= s["intensity"] <= 100 or s["intensity"] in (0x7E, 0x7F)):
        raise ValueError(f"sub-light intensity {s['intensity']}")


def _lgt_sub_bytes(s: dict, first: bool):
    head = (s["light_type"] << 3) | s["index"] if first else s["light_type"]
    return [head | (0x80 if s.get("toggle") else 0),
            (0x02 if s.get("high_beam") else 0) | (s["mode"] << 2),
            s["intensity"] | (0x80 if s.get("battery_low") else 0)]


def encode_lgt_sub_state(light_index: int, sub: list) -> bytes:
    _lgt_index(light_index)
    a, b = sub[0], sub[1] if len(sub) > 1 else None
    _lgt_range("sub-light A index", a["index"], 3, 1)
    _lgt_sub_check(a)
    if b is not None:
        _lgt_sub_check(b)    # as C: checked even when absent (index 0)
    out = [PAGE_LGT_SUB_STATE, light_index] + _lgt_sub_bytes(a, True)
    if b is None or b["index"] == 0:
        return bytes(out + [0, 0, 0])
    if b["index"] != a["index"] + 1:
        raise ValueError("second sub-light must be A+1")
    return bytes(out + _lgt_sub_bytes(b, False))


def decode_lgt_sub_state(p: bytes) -> dict:
    a = {"index": p[2] & 7, "light_type": (p[2] >> 3) & 7,
         "toggle": bool(p[2] & 0x80), "high_beam": bool(p[3] & 2),
         "mode": p[3] >> 2, "intensity": p[4] & 0x7F,
         "battery_low": bool(p[4] & 0x80)}
    b = {"index": 0 if p[5] == p[6] == p[7] == 0 else a["index"] + 1,
         "light_type": p[5] & 7, "toggle": bool(p[5] & 0x80),
         "high_beam": bool(p[6] & 2), "mode": p[6] >> 2,
         "intensity": p[7] & 0x7F, "battery_low": bool(p[7] & 0x80)}
    return {"page": PAGE_LGT_SUB_STATE, "light_index": p[1], "sub": [a, b]}


def encode_lgt_sub_caps(light_index: int, sub_index: int, *,
                        auto_intensity: bool = False, beam: bool = False,
                        n_modes: int = 0, part_of_principal: bool = False,
                        battery_capacity: int = 0xFF, std_modes: int = 0,
                        sync_brake: bool = False, light_types: int = 0,
                        modes_reserved: int = 0) -> bytes:
    _lgt_index(light_index)
    _lgt_range("sub-light index", sub_index, 4, 1)
    return bytes([PAGE_LGT_SUB_CAPS, light_index,
                  _lgt_props(auto_intensity, beam, n_modes),
                  sub_index | (0x08 if part_of_principal else 0), battery_capacity]
                 + _lgt_modes_bytes(std_modes, modes_reserved, sync_brake)
                 + [light_types])


def decode_lgt_sub_caps(p: bytes) -> dict:
    d = {"page": PAGE_LGT_SUB_CAPS, "light_index": p[1],
         "auto_intensity": bool(p[2] & 1), "beam": bool(p[2] & 2),
         "n_modes": p[2] >> 2, "sub_index": p[3] & 7,
         "part_of_principal": bool(p[3] & 8), "battery_capacity": p[4]}
    d.update(_lgt_decode_modes(p))
    return d


def lgt_mode_segments(seg) -> int:
    """Segments in a defined pattern: last lit segment's index + 1."""
    n = 0
    for i, s in enumerate(seg):
        if s:
            n = i + 1
    return n


def encode_lgt_mode(light_index: int, mode: int, pattern: int, seg=(), *,
                    segment_10ms: int = 0, duration_s: int = 0,
                    colour: int = 0) -> bytes:
    """A defined pattern must end lit (7.8.6.1): rotate "H, off" to "off, H"
    before calling, or the trailing offs read back as a shorter pattern."""
    _lgt_index(light_index)
    if not lgt_mode_defined(mode):
        raise ValueError(f"reserved mode {mode}")
    _lgt_range("pattern", pattern, LGT_PATTERN_DEFINED)
    _lgt_range("duration", duration_s, 31)
    if colour not in (0, 1, 2, 3, 7):       # 4-6 reserved (Table 7-18)
        raise ValueError(f"colour {colour}")
    seg = list(seg) + [0] * (LGT_SEGMENTS - len(seg))
    if len(seg) != LGT_SEGMENTS or any(not 0 <= s <= 3 for s in seg):
        raise ValueError(f"segments {seg}")
    if pattern == LGT_PATTERN_DEFINED and (segment_10ms == 0
                                           or lgt_mode_segments(seg) == 0):
        raise ValueError("defined pattern needs a segment time and a lit segment")
    return bytes([PAGE_LGT_MODE, light_index, mode | (pattern << 6), segment_10ms,
                  duration_s | (colour << 5)]
                 + [seg[4 * i] | (seg[4 * i + 1] << 2) | (seg[4 * i + 2] << 4)
                    | (seg[4 * i + 3] << 6) for i in range(3)])


def decode_lgt_mode(p: bytes) -> dict:
    return {"page": PAGE_LGT_MODE, "light_index": p[1], "mode": p[2] & 0x3F,
            "pattern": p[2] >> 6, "segment_10ms": p[3],
            "duration_s": p[4] & 0x1F, "colour": p[4] >> 5,
            "seg": [(p[5 + i // 4] >> (2 * (i % 4))) & 3
                    for i in range(LGT_SEGMENTS)]}


def encode_lgt_sub_modes(light_index: int, sub_index: int,
                         custom_modes: int) -> bytes:
    """custom_modes: bit N = custom mode 48 + N (Table 7-24)."""
    _lgt_index(light_index)
    _lgt_range("sub-light index", sub_index, 4, 1)
    return bytes([PAGE_LGT_SUB_MODES, light_index, sub_index, 0, 0, 0,
                  custom_modes & 0xFF, (custom_modes >> 8) & 0xFF])


def decode_lgt_sub_modes(p: bytes) -> dict:
    return {"page": PAGE_LGT_SUB_MODES, "light_index": p[1], "sub_index": p[2] & 7,
            "custom_modes": p[6] | (p[7] << 8)}


def encode_lgt_mfr(light_index: int, hw_revision: int, manufacturer_id: int,
                   model_number: int) -> bytes:
    _lgt_index(light_index)
    return bytes([PAGE_LGT_MFR, light_index, 0, hw_revision]) \
        + manufacturer_id.to_bytes(2, "little") + model_number.to_bytes(2, "little")


def decode_lgt_mfr(p: bytes) -> dict:
    return {"page": PAGE_LGT_MFR, "light_index": p[1], "hw_revision": p[3],
            "manufacturer_id": p[4] | (p[5] << 8), "model_number": p[6] | (p[7] << 8)}


def encode_lgt_product(light_index: int, sw_supplemental: int, sw_main: int,
                       serial_number: int) -> bytes:
    _lgt_index(light_index)
    return bytes([PAGE_LGT_PRODUCT, light_index, sw_supplemental, sw_main]) \
        + serial_number.to_bytes(4, "little")


def decode_lgt_product(p: bytes) -> dict:
    return {"page": PAGE_LGT_PRODUCT, "light_index": p[1], "sw_supplemental": p[2],
            "sw_main": p[3], "serial_number": int.from_bytes(p[4:8], "little")}


def encode_lgt_main_id(device_number: int, trans_type: int) -> bytes:
    return bytes([PAGE_LGT_MAIN_ID, 0xFF, 0xFF, 0xFF, 0xFF]) \
        + device_number.to_bytes(2, "little") + bytes([trans_type])


def decode_lgt_main_id(p: bytes) -> dict:
    return {"page": PAGE_LGT_MAIN_ID, "device_number": p[5] | (p[6] << 8),
            "trans_type": p[7]}


def encode_lgt_supplement(light_index: int, sub_index: int,
                          battery_pct: int) -> bytes:
    _lgt_index(light_index)
    _lgt_range("sub-light index", sub_index, 4)
    if battery_pct > 100 and battery_pct != 0xFF:
        raise ValueError(f"battery {battery_pct}")
    return bytes([PAGE_LGT_SUPPLEMENT, light_index, sub_index, 0, 0, 0, 0,
                  battery_pct])


def decode_lgt_supplement(p: bytes) -> dict:
    return {"page": PAGE_LGT_SUPPLEMENT, "light_index": p[1], "sub_index": p[2] & 7,
            "battery_pct": p[7]}


def encode_lgt_disconnect(light_index: int, controller_id: int) -> bytes:
    # Table 7-32 prints "reserved, 0x00" for byte 2; 7.16.2 has the
    # controller fill it. 7.16.2 is followed.
    _lgt_index(light_index)
    return bytes([PAGE_LGT_DISCONNECT, light_index, controller_id, 0, 0, 0, 0, 0])


def decode_lgt_disconnect(p: bytes) -> dict:
    return {"page": PAGE_LGT_DISCONNECT, "light_index": p[1], "controller_id": p[2]}


def encode_lgt_connect(light_index: int, controller_id: int, main_device: int,
                       main_trans: int, *, n_secondaries: int = 0xFF,
                       sub_index: int = 0, state: int = 0,
                       light_type: int = 0) -> bytes:
    """main_trans: the Edge sends the SHARED channel's tt (0x76 for a 0x75
    main light), which is what the secondary opens its shared slave with."""
    if light_index != LGT_INDEX_NO_CHANGE:
        _lgt_range("light index", light_index, LGT_INDEX_MAX, 1)
    if n_secondaries != 0xFF:
        _lgt_range("secondaries", n_secondaries, 62, 1)
    _lgt_range("sub-light index", sub_index, 4)
    _lgt_range("state", state, 3)
    _lgt_type(light_type)
    return bytes([PAGE_LGT_CONNECT, light_index, n_secondaries, controller_id,
                  sub_index | (state << 3) | (light_type << 5)]) \
        + main_device.to_bytes(2, "little") + bytes([main_trans])


def decode_lgt_connect(p: bytes) -> dict:
    return {"page": PAGE_LGT_CONNECT, "light_index": p[1], "n_secondaries": p[2],
            "controller_id": p[3], "sub_index": p[4] & 7, "state": (p[4] >> 3) & 3,
            "light_type": p[4] >> 5, "main_device": p[5] | (p[6] << 8),
            "main_trans": p[7]}


def encode_lgt_settings(light_index: int, controller_id: int, seq: int, *,
                        sub_index: int = 0, all_sublights: bool = False,
                        light_type: int = LGT_CMD_TYPE_ANY, auto_setting: int = 0,
                        brake_setting: int = 0, keep_focus: bool = False,
                        adjust_intensity: bool = False, beam: int = LGT_BEAM_KEEP,
                        mode: int = 0, adjustment: int = 0xFF) -> bytes:
    _lgt_index(light_index)
    _lgt_range("sub-light index", sub_index, 4)
    _lgt_range("light type", light_type, 15)
    if light_type in (1, 6) or 8 <= light_type <= 14:
        raise ValueError(f"reserved command light type {light_type}")
    _lgt_range("seq", seq, 0xFF)
    _lgt_range("auto", auto_setting, 2)
    _lgt_range("brake", brake_setting, 2)
    _lgt_range("beam", beam, 3)
    if mode != 0 and not lgt_mode_defined(mode):
        raise ValueError(f"reserved mode {mode}")
    return bytes([PAGE_LGT_SETTINGS, light_index,
                  sub_index | (0x08 if all_sublights else 0) | (light_type << 4),
                  seq, controller_id,
                  auto_setting | (brake_setting << 2) | (0x10 if keep_focus else 0)
                  | (0x20 if adjust_intensity else 0),
                  beam | (mode << 2), adjustment])


def decode_lgt_settings(p: bytes) -> dict:
    return {"page": PAGE_LGT_SETTINGS, "light_index": p[1], "sub_index": p[2] & 7,
            "all_sublights": bool(p[2] & 8), "light_type": p[2] >> 4, "seq": p[3],
            "controller_id": p[4], "auto_setting": p[5] & 3,
            "brake_setting": (p[5] >> 2) & 3, "keep_focus": bool(p[5] & 0x10),
            "adjust_intensity": bool(p[5] & 0x20), "beam": p[6] & 3,
            "mode": p[6] >> 2, "adjustment": p[7]}


def encode_lgt_decimation(timeout_ms: int, rate: int) -> bytes:
    _lgt_range("rate", rate, 1)
    return bytes([PAGE_LGT_DECIMATION, 0xFF, 0xFF, 0xFF, 0xFF]) \
        + timeout_ms.to_bytes(2, "little") + bytes([rate])


def decode_lgt_decimation(p: bytes) -> dict:
    return {"page": PAGE_LGT_DECIMATION, "timeout_ms": p[5] | (p[6] << 8),
            "rate": p[7]}


def encode_lgt_request(light_index: int, requested_page: int,
                       descriptor1: int = 0xFF, response: int = 0x80) -> bytes:
    """Page 70 as Bike Lights uses it: byte 1 the light index (0xFF when the
    requested page has none), descriptor 1 the sub-light or mode number."""
    if light_index != 0xFF:
        _lgt_index(light_index)
    if response == 0:
        raise ValueError("response 0 is invalid")
    return bytes([PAGE_COMMON_REQUEST, light_index, 0xFF, descriptor1, 0xFF,
                  response, requested_page, 0x01])


def decode_lgt_request(p: bytes) -> dict:
    if p[7] != 0x01 or p[5] == 0:
        return {"page": PAGE_COMMON_REQUEST, "raw": p}
    return {"page": PAGE_COMMON_REQUEST, "light_index": p[1],
            "requested_page": p[6], "descriptor1": p[3], "response": p[5]}


def decode_lgt_opaque(p: bytes) -> dict:
    """Carried, never interpreted: page 9 (RearVue 820, on request; pages
    7-15 are reserved), page 0 (the RearVue's first frame on a newly opened
    0x24 channel is address 1, all zero - its buffer before the first page),
    and the manufacturer range 0xF0-0xFF."""
    key = "manufacturer_specific" if p[0] >= 0xF0 else "undocumented"
    return {"page": p[0], key: True, "data": bytes(p[1:8])}


def lgt_to_shared(p: bytes) -> bytes:
    if p[0] == PAGE_LGT_MAIN_ID:
        raise ValueError("page 18 has no light index")
    return bytes([p[1], p[0]]) + bytes(p[2:8])


def lgt_from_shared(p: bytes) -> bytes:
    return bytes([p[1], p[0]]) + bytes(p[2:8])


# -- The light side: the mirror of radiant/src/profiles/radiant_light_master.c --

LGT_MODE_BEACON = 63
LGT_MODE_BEACON_STEADY = 62
LGT_MODE_BRAKE_ONLY = 61            # dark until a brake (brake_only_mode)
LGT_PAGE_PHASE = 0xF8              # RadiANT phase marker, 0x24 at address 0
LGT_PHASE_SIGNATURE = 0x52
LGT_PHASE_VERSION = 0x01
LGT_PHASE_MODE_MASK = 0x3F
LGT_PHASE_SYNC_OFF = 0x80
LGT_PHASE_EVERY = 8
LGT_CONTROLLER_TIMEOUT_MSGS = 963  # 2 min at 4084 counts
LGT_EVENT_REPEATS = 3
LGT_DISCONNECT_REPEATS = 4
LGT_REQUEST_DEFAULT = 2
LGT_MAX_SECONDARIES = 8
LGT_MAX_CUSTOM = 4
LGT_MISSED_ROUNDS = 4  # poll rounds without page 1 before a secondary is not relayed
# A Light Settings for every light, again to a secondary whose page 1 does not show it.
LGT_REPEAT_TRIES, LGT_REPEAT_MSGS = 4, 160
LGT_LEVEL_OFF, LGT_LEVEL_LOW, LGT_LEVEL_MED, LGT_LEVEL_HIGH = 0, 1, 2, 3
LGT_UNCONNECTED, LGT_MAIN, LGT_SECONDARY = "unconnected", "main", "secondary"
LGT_ACT_OPEN_SHARED_MASTER = "open-shared-master"
LGT_ACT_OPEN_SHARED_SLAVE = "open-shared-slave"
LGT_ACT_CLOSE_SHARED = "close-shared"
_LGT_MSG_US_NUM = 4084 * 1000000
_LGT_MSG_US_DEN = 32768
LGT_MSG_COUNTS = 4084              # one message in counts of 1/32768 s
_LGT_MSG_US = 124634               # a message, rounded to the microsecond
LGT_FOREIGN_MSGS = 80              # 10 s without a marker: a foreign main
LGT_MARKER_JITTER = 33             # counts (1 ms): a marker set, not held
LGT_HOLD_BUDGET = 8192             # counts (250 ms) a flash may be held
LGT_HOLD_CYCLE_MSGS = 16           # messages before the budget comes back
# Override sources (LightMaster.override): the page 34 brake, the light's own
# brake sensor, and from LGT_OVR_MAKER up a maker's own.
LGT_OVR_BRAKE, LGT_OVR_BRAKE_LOCAL, LGT_OVR_MAKER = 0, 1, 2
LGT_OVERRIDES = 4
LGT_OVR_UNTIL_CLEARED = 0xFFFF     # an override's time: until cleared
LGT_BRAKE_TIMEOUT_MS = 5000        # 7.18.7 force with no cancel ends after this


def _lgt_cnt_us(cnt: int) -> int:
    return cnt * 15625 // 512


def _lgt_us_cnt(us: int) -> int:
    return (us * 512 + 7812) // 15625


def encode_lgt_phase(mode: int, net_count: int, sync_off: bool = False,
                     sub: int = 0) -> bytes:
    """RadiANT phase marker, SHARED layout (address 0): the main's mode (for
    sniffers), group sync off, the network count of the message carrying it
    (mod 65536) and the sub-message offset in 1/256 of a message."""
    _lgt_range("mode", mode, LGT_MODE_CUSTOM_LAST)
    _lgt_range("sub", sub, 0xFF)
    return bytes([0, LGT_PAGE_PHASE, LGT_PHASE_SIGNATURE, LGT_PHASE_VERSION,
                  mode | (LGT_PHASE_SYNC_OFF if sync_off else 0),
                  net_count & 0xFF, (net_count >> 8) & 0xFF, sub])


def decode_lgt_phase(p: bytes):
    """{mode, sync_off, net_count, sub}, or None unless page, signature and
    version match. Byte 4 bit 6 is reserved and ignored."""
    if (p[1] != LGT_PAGE_PHASE or p[2] != LGT_PHASE_SIGNATURE
            or p[3] != LGT_PHASE_VERSION):
        return None
    return {"mode": p[4] & LGT_PHASE_MODE_MASK,
            "sync_off": bool(p[4] & LGT_PHASE_SYNC_OFF),
            "net_count": p[5] | (p[6] << 8), "sub": p[7]}


# -- Group sync across riders: the mirror of radiant_light_sync.c --

LGT_PAGE_GROUP = 0xF9               # group phase, 0x23 broadcast rotation
LGT_PAGE_GROUP_CMD = 0xFA           # group sync on/off, a controller's command
LGT_GROUP_SIGNATURE = 0x52
LGT_GROUP_VERSION = 0x01
LGT_GROUP_RELAY = 0x80
LGT_GROUP_CMD_ON = 0x01
LGT_GROUP_EVERY = 8                 # 0x23 messages between 0xF9 pages
LGT_SYNC_CYCLE = 65536              # counts of 1/32768 s: 2 s
LGT_SYNC_SMALL = 655                # 20 ms: applied at once
LGT_SYNC_CONSISTENT = 164           # 5 ms: switch hysteresis
LGT_SYNC_AGE_MAX = 72               # about 7.8 h and over
LGT_SYNC_AGE_OCTAVE = 8            # codes per doubling of age
LGT_SYNC_MEMBERS = 16
LGT_SYNC_WINDOW_MS = 1100
LGT_SYNC_PERIOD_MS = 20000
LGT_SYNC_BURST_PERIOD_MS = 5000
LGT_SYNC_BURST_MS = 60000
LGT_SYNC_LEASE_MS = 300000
LGT_SYNC_MEMORY_MS = 600000
LGT_SYNC_TRIP_MS = 1800000
LGT_SYNC_MAX_SWITCHES = 6
LGT_SYNC_CANDS = 4
LGT_SYNC_RATE_MAX = 6554           # counts per 1000 s (200 ppm)
LGT_SYNC_LEFT = 4
LGT_SYNC_OFF, LGT_SYNC_LEAD, LGT_SYNC_FOLLOW = 0, 1, 2
_LGT_MIN_MS = 60000


def encode_lgt_group(pos: int, domain: int, age: int, relay: bool = False) -> bytes:
    """Page 0xF9, broadcast layout: the sender's position in the 2 s cycle
    (counts), the domain (founder's device number, never 0), the age code
    and the relay bit. ValueError where radiant_light_group_encode() says
    -EINVAL (domain 0, age above the maximum)."""
    if not 0 <= pos <= 0xFFFF:
        raise ValueError("pos 0-65535")
    if not 1 <= domain <= 0xFFFF or not 0 <= age <= LGT_SYNC_AGE_MAX:
        raise ValueError("domain 1-65535, age 0-9")
    return bytes([LGT_PAGE_GROUP, LGT_GROUP_SIGNATURE, LGT_GROUP_VERSION,
                  pos & 0xFF, pos >> 8, domain & 0xFF, domain >> 8,
                  age | (LGT_GROUP_RELAY if relay else 0)])


def decode_lgt_group(p: bytes):
    """{page, pos, domain, age, relay}, or None where the C decoder refuses:
    wrong page, signature or version, domain 0, age above the maximum."""
    if (p[0] != LGT_PAGE_GROUP or p[1] != LGT_GROUP_SIGNATURE
            or p[2] != LGT_GROUP_VERSION):
        return None
    domain = p[5] | (p[6] << 8)
    age = p[7] & ~LGT_GROUP_RELAY & 0xFF
    if domain == 0 or age > LGT_SYNC_AGE_MAX:
        return None
    return {"page": LGT_PAGE_GROUP, "pos": p[3] | (p[4] << 8), "domain": domain,
            "age": age, "relay": bool(p[7] & LGT_GROUP_RELAY)}


def encode_lgt_group_cmd(index: int, seq: int, on: bool) -> bytes:
    """Page 0xFA, broadcast layout: [1] light index (0 every light),
    [4] seq (echoed on page 1), [5] bit 0 on. ValueError for an index over 63."""
    if not 0 <= index <= LGT_INDEX_MAX or not 0 <= seq <= 0xFF:
        raise ValueError("index 0-63, seq 0-255")
    return bytes([LGT_PAGE_GROUP_CMD, index, LGT_GROUP_SIGNATURE, LGT_GROUP_VERSION,
                  seq, LGT_GROUP_CMD_ON if on else 0, 0xFF, 0xFF])


def decode_lgt_group_cmd(p: bytes):
    """{page, index, seq, on}, or None where the C decoder refuses: wrong
    page, index over 63, signature, version, reserved flag bits set."""
    if (p[0] != LGT_PAGE_GROUP_CMD or p[1] > LGT_INDEX_MAX
            or p[2] != LGT_GROUP_SIGNATURE or p[3] != LGT_GROUP_VERSION
            or p[5] & ~LGT_GROUP_CMD_ON & 0xFF):
        return None
    return {"page": LGT_PAGE_GROUP_CMD, "index": p[1], "seq": p[4],
            "on": bool(p[5] & LGT_GROUP_CMD_ON)}


def _lgt_decode_group(p: bytes) -> dict:
    d = decode_lgt_group(p)
    return d if d is not None else decode_lgt_opaque(p)


def _lgt_decode_group_cmd(p: bytes) -> dict:
    d = decode_lgt_group_cmd(p)
    return d if d is not None else decode_lgt_opaque(p)


_LGT_AGE_STEP = (1024, 1117, 1218, 1328, 1448, 1579, 1722, 1878)   # 1024 * 2^(j/8)


def lgt_sync_age_code(age_ms: int) -> int:
    """0 under a minute, else 1 + 8 * log2(minutes) rounded down (eight steps
    per doubling), at most LGT_SYNC_AGE_MAX."""
    age_ms &= 0xFFFFFFFF
    mins = age_ms // _LGT_MIN_MS
    if mins == 0:
        return 0
    k = mins.bit_length() - 1
    if k > (LGT_SYNC_AGE_MAX - 1) // 8:
        return LGT_SYNC_AGE_MAX
    q = age_ms * 1024 // (_LGT_MIN_MS << k)
    j = 0
    while j < 7 and q >= _LGT_AGE_STEP[j + 1]:
        j += 1
    return 1 + 8 * k + j


def lgt_sync_age_floor_ms(code: int) -> int:
    """The shortest age, in ms, that `code` stands for (0 for code 0)."""
    if code == 0:
        return 0
    code = min(code, LGT_SYNC_AGE_MAX)
    base = _LGT_MIN_MS << ((code - 1) // 8)
    return (base * _LGT_AGE_STEP[(code - 1) % 8] + 1023) // 1024


def _u32(v: int) -> int:
    return v & 0xFFFFFFFF


def _s16(v: int) -> int:
    v &= 0xFFFF
    return v - 0x10000 if v & 0x8000 else v


def _cdiv(a: int, b: int) -> int:
    """C integer division (truncates toward zero)."""
    q = abs(a) // abs(b)
    return q if (a >= 0) == (b >= 0) else -q


class LightSync:
    """Group sync across riders, the mirror of radiant_light_sync.c method
    for method: init (the constructor), step, heard, take, advert. Times in
    the caller's ms clock, uint32 wrap as in C. `stats` mirrors
    struct radiant_light_sync_stats."""

    def __init__(self, self_dev: int, now_ms: int):
        self.self_dev = self_dev
        self.active = self.in_window = self.tripped = self.follow_known = False
        self.role = LGT_SYNC_OFF
        self.domain = 0
        self.born_ms = self.now_ms = self.start_ms = 0
        self.window_start_ms = self.next_window_ms = self.last_member_ms = 0
        self.trip_until_ms = self.window_no = 0
        self.heard_ = []                   # dicts: dev, domain, age, relay, off
        self.cand = []                     # [domain, off] best first, at most LGT_SYNC_CANDS
        self.cand_window = 0
        self.busy = self.win_busy = False
        # Frequency: counts per 1000 s; not yet issued (x 1e6); issued.
        self.rate = self.rate_acc = self.drift = 0
        self.rate_ms, self.rate_ref, self.step_ms = 0, False, 0
        self.left = [0] * LGT_SYNC_LEFT
        self.left_ms = [0] * LGT_SYNC_LEFT
        self.left_born_ms = [0] * LGT_SYNC_LEFT     # its birth, as held
        self.ev_ms = []                    # newest last, at most 2
        self.sw_ms = []
        self.pending, self.pending_set = 0, False
        self.stats = dict(windows=0, heard=0, corrections=0, large=0, switches=0,
                          flip_backs=0, trips=0, last_median=0, last_members=0)
        self.now_ms = _u32(now_ms)
        self._restart()

    @property
    def n_heard(self) -> int:
        return len(self.heard_)

    # -- helpers --
    @staticmethod
    def _code_floor_ms(code: int) -> int:
        return lgt_sync_age_floor_ms(code)

    @staticmethod
    def _within(now: int, t: int, span: int) -> bool:
        return _u32(now - t) < span

    @staticmethod
    def _reached(now: int, t: int) -> bool:
        return _u32(now - t) < 0x80000000

    def _own_code(self) -> int:
        return lgt_sync_age_code(_u32(self.now_ms - self.born_ms))

    @staticmethod
    def _better(code_a, a, code_b, b) -> bool:
        """Domain a before b, to rank candidates: older, then the lower ID."""
        return code_a > code_b or (code_a == code_b and a < b)

    @staticmethod
    def _worth_switching(code_a, a, code_b, b, held) -> bool:
        """Worth leaving this light's domain (ID b, code_b) for a: established
        over new; else on age only when at least twice as old as `held` (the
        oldest domain held in the last 10 min, aged to now); lost when this
        light's is twice as old; in between the lower ID. Against `held`, a
        step by age always goes higher than anything held in the last 10 min
        and a step by ID always to a lower ID, so no chain comes round."""
        if code_b == 0 or code_a == 0:
            return code_a > code_b or (code_a == code_b and a < b)
        if code_a >= held + LGT_SYNC_AGE_OCTAVE:
            return True
        if code_b >= code_a + LGT_SYNC_AGE_OCTAVE:
            return False
        return a < b

    def _held_code(self, own: int) -> int:
        """The age code now of the oldest domain held in the last 10 min, own
        (code `own`) included. Domains left by founding (the lease) are not
        remembered."""
        held = own
        for i in range(LGT_SYNC_LEFT):
            if self.left[i] and self._within(self.now_ms, self.left_ms[i], LGT_SYNC_MEMORY_MS):
                held = max(held, lgt_sync_age_code(_u32(self.now_ms - self.left_born_ms[i])))
        return held

    @staticmethod
    def _median(v: list) -> int:
        # Offsets lie on the 2 s cycle: each is unwrapped around the first,
        # so two either side of +-1 s are neighbours, not 2 s apart; the
        # result is wrapped back.
        v = [v[0]] + [v[0] + _s16(x - v[0]) for x in v[1:]]
        n = len(v)
        # Centred back into one turn, so which member came first does not
        # pick the frame (and with it which of two middles is "farther").
        c = _cdiv(sum(v), n)
        if c > 32767:
            v = [x - 65536 for x in v]
        elif c < -32768:
            v = [x + 65536 for x in v]
        v.sort()
        if n & 1:
            return _s16(v[n // 2])
        mean = _cdiv(v[n // 2 - 1] + v[n // 2], 2)
        # Two middles far apart (a subgroup rejoining): the one farther out.
        if mean > LGT_SYNC_SMALL:
            return _s16(v[n // 2])
        if mean < -LGT_SYNC_SMALL:
            return _s16(v[n // 2 - 1])
        return _s16(mean)

    MEMBERS, REFOUNDED, ANY = 0, 1, 2

    def _refounded(self, h, code: int) -> bool:
        """A restarted founder founding again under our domain ID: while we
        carry an age, an age-0 entry from the founder's own ID; while we are
        age 0 and our domain is our own ID, any aged entry of it."""
        if h["domain"] != self.domain:
            return False
        if code != 0:
            return h["age"] == 0 and h["dev"] == h["domain"]
        return h["age"] != 0 and self.domain == self.self_dev

    def _domain_median(self, domain: int, which: int = 2, code: int = 0):
        """(median, n) of the entries of `domain` heard that `which` selects
        (MEMBERS skips refounded ones, REFOUNDED keeps only them), members
        proper if any, else relays; None when none."""
        def pick(h):
            if h["domain"] != domain:
                return False
            if which == self.MEMBERS and self._refounded(h, code):
                return False
            if which == self.REFOUNDED and not self._refounded(h, code):
                return False
            return True
        v = [h["off"] for h in self.heard_ if pick(h) and not h["relay"]]
        r = [h["off"] for h in self.heard_ if pick(h) and h["relay"]]
        if v:
            return self._median(v), len(v)
        if r:
            return self._median(r), len(r)
        return None

    def _found(self) -> None:
        self.domain = self.self_dev
        self.born_ms = self.now_ms
        self.last_member_ms = self.now_ms
        self.cand = []
        self._rate_reset()

    def _rate_reset(self) -> None:
        self.rate = self.rate_acc = 0
        self.rate_ref = False

    def _restart(self) -> None:
        self._found()
        self.start_ms = self.now_ms
        self.next_window_ms = self.now_ms
        self.in_window = False
        self.heard_ = []
        self.pending_set = False
        self.follow_known = False
        self.drift = 0
        self.step_ms = self.now_ms

    def _breaker_event(self) -> None:
        if len(self.ev_ms) == 2:
            self.ev_ms = self.ev_ms[1:]
        self.ev_ms.append(self.now_ms)
        if (len(self.ev_ms) == 2
                and self._within(self.now_ms, self.ev_ms[0], LGT_SYNC_MEMORY_MS)):
            self.tripped = True
            self.trip_until_ms = _u32(self.now_ms + LGT_SYNC_TRIP_MS)
            self.in_window = False
            self.pending_set = False
            self.ev_ms = []
            self.stats["trips"] += 1

    def _set_pending(self, c: int) -> None:
        self.pending = c
        self.pending_set = c != 0

    def _switch_to(self, domain: int, code: int, off: int) -> None:
        for i in range(LGT_SYNC_LEFT):
            if (self.left[i] == domain
                    and self._within(self.now_ms, self.left_ms[i], LGT_SYNC_MEMORY_MS)):
                self.stats["flip_backs"] += 1
                self._breaker_event()
                if self.tripped:
                    return
                break
        slot = 0
        for i in range(LGT_SYNC_LEFT):
            if self.left[i] == 0:
                slot = i
                break
            if _u32(self.now_ms - self.left_ms[i]) > _u32(self.now_ms - self.left_ms[slot]):
                slot = i
        self.left[slot] = self.domain
        self.left_ms[slot] = self.now_ms
        self.left_born_ms[slot] = self.born_ms
        sw = [t for t in self.sw_ms if self._within(self.now_ms, t, LGT_SYNC_MEMORY_MS)]
        if len(sw) == LGT_SYNC_MAX_SWITCHES + 1:
            sw = sw[1:]
        sw.append(self.now_ms)
        self.sw_ms = sw
        self.stats["switches"] += 1
        self._rate_reset()
        self.domain = domain
        self.born_ms = _u32(self.now_ms - self._code_floor_ms(code))
        self.last_member_ms = self.now_ms
        self.cand = []
        if len(sw) > LGT_SYNC_MAX_SWITCHES:
            self._breaker_event()
            if self.tripped:
                return
        if -LGT_SYNC_SMALL <= off <= LGT_SYNC_SMALL:
            self._set_pending(-off)
        else:
            self._set_pending(-off if off > 0 else -(off + LGT_SYNC_CYCLE))

    def _evaluate_lead(self, busy: bool) -> None:
        code = self._own_code()
        prev = _u32(self.cand_window + 1) == self.window_no
        if busy:
            # Mid-hold: offsets are against a phase still moving; members
            # heard still keep the lease.
            for h in self.heard_:
                if h["domain"] == self.domain:
                    self.last_member_ms = self.now_ms
            self.cand = []
            return
        c = []                                   # [domain, code, med]
        for h in self.heard_:
            if h["domain"] == self.domain and not self._refounded(h, code):
                self.last_member_ms = self.now_ms
                if h["age"] > code:
                    self.born_ms = _u32(self.now_ms - self._code_floor_ms(h["age"]))
                    code = h["age"]
                continue
            if h["domain"] == self.domain and code != 0:
                continue
            e = next((x for x in c if x[0] == h["domain"]), None)
            if e is None:
                c.append([h["domain"], h["age"], 0])
            elif h["age"] > e[1]:
                e[1] = h["age"]
        kept = []
        held = self._held_code(code)
        for e in c:
            if not self._worth_switching(e[1], e[0], code, self.domain, held):
                continue
            mm = self._domain_median(
                e[0], self.REFOUNDED if e[0] == self.domain else self.ANY, code)
            if mm is None:
                continue
            e[2] = mm[0]
            j = len(kept)
            kept.append(e)
            while j > 0 and self._better(kept[j][1], kept[j][0], kept[j - 1][1],
                                         kept[j - 1][0]):
                kept[j], kept[j - 1] = kept[j - 1], kept[j]
                j -= 1
        if prev:
            for e in kept:
                for cd in self.cand:
                    d = _s16(e[2] - cd[1])
                    if cd[0] == e[0] and -LGT_SYNC_CONSISTENT <= d <= LGT_SYNC_CONSISTENT:
                        self._switch_to(e[0], e[1], e[2])
                        return
        self.cand = [[e[0], _s16(e[2])] for e in kept[:LGT_SYNC_CANDS]]
        self.cand_window = self.window_no
        mm = self._domain_median(self.domain, self.MEMBERS, code)
        if mm is None:
            return
        med, n = mm
        self.stats["last_median"] = _s16(med)
        self.stats["last_members"] = n
        if -LGT_SYNC_SMALL <= med <= LGT_SYNC_SMALL:
            dt = _u32(self.now_ms - self.rate_ms)
            self._set_pending(_cdiv(-med, 2))
            if self.pending_set:
                self.stats["corrections"] += 1
            # What is left after the last correction is drift: a quarter of
            # it into the rate (leak 1/8), only if two crystals could drift
            # that far (100 ppm + 1 ms).
            if (self.rate_ref and dt >= 1000
                    and abs(med) <= (dt * 3277) // 1000000 + 33):
                r = (self.rate - _cdiv(self.rate, 8)
                     + _cdiv(_cdiv(-med * 1000000, dt), 4))
                self.rate = max(-LGT_SYNC_RATE_MAX, min(LGT_SYNC_RATE_MAX, r))
            self.rate_ms = self.now_ms
            self.rate_ref = True
        elif med > 0:
            self.stats["large"] += 1
            self.rate_ref = False                     # not drift
            self._breaker_event()
            if not self.tripped:
                self._set_pending(-med)

    def _evaluate_follow(self, main_dev: int) -> None:
        for h in self.heard_:
            if h["dev"] == main_dev:
                self.domain = h["domain"]
                self.born_ms = _u32(self.now_ms - self._code_floor_ms(h["age"]))
                self.follow_known = True
                self.last_member_ms = self.now_ms

    # -- API --
    def step(self, now_ms: int, role: int, main_dev: int = 0, busy: bool = False) -> bool:
        """True while a scan window should be open (radiant_light_sync_step)."""
        now_ms = _u32(now_ms)
        dt = _u32(now_ms - self.step_ms)
        self.step_ms = now_ms
        self.now_ms = now_ms
        self.role = role
        self.busy = busy
        # Busy at any step of a window spoils all of it.
        self.win_busy = self.win_busy or (self.in_window and busy)
        if role == LGT_SYNC_OFF:
            self.active = self.in_window = self.pending_set = False
            return False
        if not self.active:
            self.active = True
            self.start_ms = self.next_window_ms = now_ms
            self.in_window = False
        if self.tripped:
            if not self._reached(now_ms, self.trip_until_ms):
                return False
            self.tripped = False
            self._restart()
        if (role == LGT_SYNC_LEAD
                and not self._within(now_ms, self.last_member_ms, LGT_SYNC_LEASE_MS)):
            self._found()
        if role == LGT_SYNC_LEAD and not busy and self.rate != 0 and dt <= 10000:
            self.rate_acc += self.rate * dt
            c = _cdiv(self.rate_acc, 1000000)
            if c:
                self.rate_acc -= c * 1000000
                self.drift += c
        if self.in_window:
            if not self._reached(now_ms, _u32(self.window_start_ms + LGT_SYNC_WINDOW_MS)):
                return True
            self.in_window = False
            self.stats["windows"] += 1
            if role == LGT_SYNC_LEAD:
                self._evaluate_lead(busy or self.win_busy)
            else:
                self.cand = []
                self._evaluate_follow(main_dev)
            burst = self._within(self.window_start_ms, self.start_ms, LGT_SYNC_BURST_MS)
            self.next_window_ms = _u32(self.window_start_ms + (
                LGT_SYNC_BURST_PERIOD_MS if burst else LGT_SYNC_PERIOD_MS))
            return False
        if self._reached(now_ms, self.next_window_ms):
            self.in_window = True
            self.window_start_ms = now_ms
            self.win_busy = busy
            self.window_no = _u32(self.window_no + 1)
            self.heard_ = []
            return True
        return False

    def heard(self, dev: int, g: dict, off: int) -> None:
        """A 0xF9 (decoded: domain, age, relay) from `dev` in the open window;
        `off` = own position minus the sender's, int16 counts."""
        if not self.in_window or dev == self.self_dev or dev == 0:
            return
        h = next((x for x in self.heard_ if x["dev"] == dev), None)
        if h is None:
            if len(self.heard_) == LGT_SYNC_MEMBERS:
                return
            h = {}
            self.heard_.append(h)
        h.update(dev=dev, domain=g["domain"], age=min(g["age"], LGT_SYNC_AGE_MAX),
                 relay=bool(g["relay"]), off=_s16(off))
        self.stats["heard"] += 1

    def take(self):
        """The correction decided at the last window (counts, negative: back),
        consumed; None when none."""
        if not self.pending_set:
            return None
        c = self.pending
        self.pending_set = False
        for cd in self.cand:
            cd[1] = _s16(cd[1] + c)
        return c

    def take_drift(self):
        """The drift correction issued since the last read (counts, for
        LightMaster.group_drift), consumed; None when none."""
        if not self.drift:
            return None
        c, self.drift = self.drift, 0
        for cd in self.cand:
            cd[1] = _s16(cd[1] + c)
        return c

    def advert(self):
        """(domain, age byte) for this light's 0xF9, or None: send none."""
        if not self.active or self.tripped or self.busy:
            return None
        age = self._own_code()
        if self.role == LGT_SYNC_FOLLOW:
            return (self.domain, age | LGT_GROUP_RELAY) if self.follow_known else None
        return (self.domain, age) if self.domain else None


class LightMaster:
    """A bike light's own side: next() once per 0x23 broadcast message,
    rx() for controller pages, next_shared()/rx_shared() on the 0x24 shared
    channel, action() for channel changes, tick()/level() for the pattern
    clock. Same rules, order and numbers as the C master."""

    def __init__(self, light_type: int, std_modes: int, *, beacon_modes=True,
                 beacon_level=0, custom=(), radar_supported=False, beam=False,
                 intensity_capable=False, battery_capacity=0xFF, battery=2,
                 initial_mode=0, hw_revision=1, manufacturer_id=255,
                 model_number=1, sw_main=1, sw_supplemental=0xFF,
                 serial_number=0xFFFFFFFF, device_number=1, trans_type=0x05,
                 controller_timeout_msgs=0, group_sync=False, sync_brake=False,
                 auto_intensity=False, brake_timeout_ms=0, brake_only_mode=False):
        _lgt_type(light_type)
        if (std_modes & ~0x7FFE or len(custom) > LGT_MAX_CUSTOM
                or not 1 <= battery <= 7 or beacon_level > LGT_LEVEL_HIGH
                or device_number == 0 or not 0 <= brake_timeout_ms <= 0xFFFF):
            raise ValueError("bad light configuration")
        self.light_type, self.std_modes = light_type, std_modes
        self.beacon_modes, self.beacon_level_cfg = beacon_modes, beacon_level
        self.brake_only_mode = brake_only_mode
        first = self._first_custom()
        self.custom = []
        for i, c in enumerate(custom):
            d = dict(c, mode=first - i)
            encode_lgt_mode(0, d["mode"], d["pattern"], d.get("seg", ()),
                            segment_10ms=d.get("segment_10ms", 0),
                            duration_s=d.get("duration_s", 0),
                            colour=d.get("colour", 0))
            self.custom.append(d)
        self.radar_supported, self.beam = radar_supported, beam
        self.intensity_capable = intensity_capable
        # Page 2: page 34's Brake Override lights the light (LGT_OVR_BRAKE,
        # HIGH); page 34 turns auto intensity on and off.
        self.sync_brake, self.auto_intensity = sync_brake, auto_intensity
        self.brake_timeout_ms = brake_timeout_ms or LGT_BRAKE_TIMEOUT_MS
        self.battery_capacity, self.battery = battery_capacity, battery
        self.ident = dict(hw_revision=hw_revision, manufacturer_id=manufacturer_id,
                          model_number=model_number, sw_main=sw_main,
                          sw_supplemental=sw_supplemental,
                          serial_number=serial_number)
        self.device_number, self.trans_type = device_number, trans_type
        self.group_sync = group_sync
        self.timeout = controller_timeout_msgs or LGT_CONTROLLER_TIMEOUT_MSGS
        if not self.mode_supported(initial_mode):
            raise ValueError(f"initial mode {initial_mode} not supported")
        self.role, self.index, self.controller_id = LGT_UNCONNECTED, 0, 0
        self.seq = LGT_SEQ_UNINIT
        self.mode = self.prev_mode = initial_mode
        self.high_beam = False
        self.intensity = self.prev_intensity = self._default_intensity(initial_mode)
        self.auto_on = False
        # Overrides: messages left (0 off, LGT_OVR_UNTIL_CLEARED held) and
        # level, per source.
        self.ovr_left = [0] * LGT_OVERRIDES
        self.ovr_level = [LGT_LEVEL_OFF] * LGT_OVERRIDES
        self.m = self.ctrl_last = self.slot = self.event_left = 0
        self.req = None                    # [page, descriptor, copies left]
        self.relay_next = 0
        self.main_device = self.main_trans = 0
        # [index or 0, page1 or None, missed, repeats owed, behind,
        #  sequence numbers: shown last, last sent before `again`, last sent]
        self.secondaries = []
        self.sm = self.poll_i = self.poll_left = 0
        self.fwd, self.fwd_left, self.fwd_acked = b"", 0, False
        self.again, self.again_sm = b"", 0  # the command kept for repeats
        self.disc_left = 0
        self.sreq = None
        # Pattern position: (tick_n - phase_origin) mod 65536 messages plus
        # phase_cnt counts (1/32768 s, 0..4083), the network count.
        self.tick_n = self.phase_origin = self.mode_start = self.phase_cnt = 0
        self.marker_due = False
        self.locked = self.marker_heard = self.main_sync_off = False
        self.marker_tick = 0
        # Holds: counts still to absorb, what this ~2 s cycle may absorb.
        self.hold_left, self.hold_budget = 0, LGT_HOLD_BUDGET
        self.corr, self.corr_set, self.drift = 0, False, 0
        self.held_cycle = self.held_max = self.refill_tick = 0
        # Group sync.
        self.rider_sync_off = self.group_due = False
        self.group_domain = self.group_age = 0
        self.pending = None                # (action, device, trans)
        self.applied = []                  # (mode, high_beam, intensity)

    # -- modes --
    def _first_custom(self) -> int:
        return 60 if self.brake_only_mode else 61 if self.beacon_modes else 63

    def _unlit(self, mode: int) -> bool:
        """No light of its own: off, or mode 61 (an override shows)."""
        return mode == 0 or (self.brake_only_mode and mode == LGT_MODE_BRAKE_ONLY)

    def mode_supported(self, mode: int) -> bool:
        if mode == 0:
            return True
        if mode <= LGT_MODE_STANDARD_LAST:
            return bool(self.std_modes & (1 << mode))
        if self.beacon_modes and mode in (LGT_MODE_BEACON, LGT_MODE_BEACON_STEADY):
            return True
        if self.brake_only_mode and mode == LGT_MODE_BRAKE_ONLY:
            return True
        return 0 <= self._first_custom() - mode < len(self.custom)

    def n_modes(self) -> int:
        return (bin(self.std_modes).count("1") + (2 if self.beacon_modes else 0)
                + (1 if self.brake_only_mode else 0) + len(self.custom))

    def _beacon_level(self) -> int:
        if self.beacon_level_cfg:
            return self.beacon_level_cfg
        return LGT_LEVEL_MED if self.light_type == 0 else LGT_LEVEL_HIGH

    def mode_desc(self, mode: int):
        """dict(pattern, segment_10ms, duration_s, colour, seg) or None."""
        if mode == 0 or not self.mode_supported(mode):
            return None
        d = dict(pattern=LGT_PATTERN_STEADY, segment_10ms=0, duration_s=0,
                 colour=0, seg=[0] * LGT_SEGMENTS)
        beacon = self.beacon_modes and mode in (LGT_MODE_BEACON, LGT_MODE_BEACON_STEADY)
        if self._unlit(mode):
            pass                                 # 61: steady, every level off
        elif mode > LGT_MODE_STANDARD_LAST and not beacon:
            # The maker's own: from _first_custom() down.
            c = self.custom[self._first_custom() - mode]
            d.update(pattern=c["pattern"], segment_10ms=c.get("segment_10ms", 0),
                     duration_s=c.get("duration_s", 0), colour=c.get("colour", 0),
                     seg=(list(c.get("seg", ())) + [0] * LGT_SEGMENTS)[:LGT_SEGMENTS])
        elif beacon:
            base = LGT_LEVEL_OFF if mode == LGT_MODE_BEACON else LGT_LEVEL_LOW
            d.update(pattern=LGT_PATTERN_DEFINED, segment_10ms=10,
                     seg=[base] * 9 + [self._beacon_level()] + [0, 0])
        elif mode <= 5:
            d["seg"][0] = (LGT_LEVEL_HIGH, LGT_LEVEL_HIGH, LGT_LEVEL_MED,
                           LGT_LEVEL_LOW, LGT_LEVEL_LOW)[mode - 1]
        elif mode in (6, 7):
            d.update(pattern=LGT_PATTERN_DEFINED, segment_10ms=100 if mode == 6 else 25)
            d["seg"][1] = LGT_LEVEL_HIGH
        elif mode in (8, 9):
            d["pattern"] = LGT_PATTERN_RANDOM
        else:
            d.update(pattern=LGT_PATTERN_DEFINED, segment_10ms=50,
                     duration_s=4 if mode in (10, 12) else 0)
            d["seg"][1] = LGT_LEVEL_HIGH
        return d

    def _mode_page(self, mode: int):
        d = self.mode_desc(mode)
        if d is None:
            return None
        return encode_lgt_mode(self.index, mode, d["pattern"], d["seg"],
                               segment_10ms=d["segment_10ms"],
                               duration_s=d["duration_s"], colour=d["colour"])

    def _default_intensity(self, mode: int) -> int:
        if self._unlit(mode):
            return 0
        return (100, 80, 60, 40, 20)[mode - 1] if mode <= 5 else 100

    def _timed(self, mode: int) -> bool:
        d = self.mode_desc(mode) if mode else None
        return bool(d and d["duration_s"])

    def _event(self) -> None:
        self.event_left = LGT_EVENT_REPEATS

    def _auto_shown(self) -> bool:
        return self.auto_intensity and self.auto_on and not self._unlit(self.mode)

    def _output(self) -> None:
        self.applied.append((self.mode, self.high_beam,
                             LGT_INTENSITY_AUTO if self._auto_shown() else self.intensity))

    def _brake_shown(self) -> bool:
        """A brake source is on, and the light is: page 1 says 0xFD."""
        return self.mode != 0 and bool(self.ovr_left[LGT_OVR_BRAKE]
                                       or self.ovr_left[LGT_OVR_BRAKE_LOCAL])

    @staticmethod
    def _ms_msgs(ms: int) -> int:
        """Messages in `ms`, rounded up, at most 0xFFFE."""
        return min((ms * 32768 + LGT_MSG_COUNTS * 1000 - 1) // (LGT_MSG_COUNTS * 1000),
                   0xFFFE)

    def _set_override(self, src: int, level: int, ms: int) -> None:
        was = self._brake_shown()
        if level == LGT_LEVEL_OFF or ms == 0:
            self.ovr_left[src], self.ovr_level[src] = 0, LGT_LEVEL_OFF
        else:
            self.ovr_left[src] = ms if ms == LGT_OVR_UNTIL_CLEARED else self._ms_msgs(ms)
            self.ovr_level[src] = level
        if self._brake_shown() != was:
            self._event()                        # page 1's intensity changed

    def _set_mode(self, mode: int) -> None:
        if mode == self.mode:
            return
        if not self._timed(self.mode):
            self.prev_mode, self.prev_intensity = self.mode, self.intensity
        self.mode = mode
        self.intensity = self._default_intensity(mode)
        self.mode_start = self.tick_n
        if (self.role == LGT_UNCONNECTED or (self.role == LGT_MAIN
                                             and not self.secondaries)) \
                and not self._group_on():
            # On its own (a main with no secondaries too) the pattern starts
            # now; in a network it keeps the network's phase, in group sync
            # the group's.
            self.phase_origin, self.phase_cnt, self.hold_left = self.tick_n, 0, 0
            self.corr_set, self.drift = False, 0
        if mode == 0:
            # Truly off (not mode 61): a brake under way does not come back with the
            # next lit mode.
            self.ovr_left[LGT_OVR_BRAKE] = self.ovr_left[LGT_OVR_BRAKE_LOCAL] = 0

    def _group_on(self) -> bool:
        return self.group_sync and not self.rider_sync_off

    def _shift_phase(self, c: int) -> None:
        """Move the phase by `c` counts (negative: back), whole messages
        into phase_origin (C truncating division, then floored)."""
        t = self.phase_cnt + c
        msgs = _cdiv(t, LGT_MSG_COUNTS)
        r = t - msgs * LGT_MSG_COUNTS
        if r < 0:
            r += LGT_MSG_COUNTS
            msgs -= 1
        self.phase_cnt = r
        self.phase_origin = _u32(self.phase_origin - msgs)

    def _shared_open(self) -> bool:
        return ((self.role == LGT_MAIN and self.secondaries)
                or self.role == LGT_SECONDARY or self.disc_left > 0)

    def _to_unconnected(self, tell: bool) -> None:
        had = self._shared_open()
        if self.role == LGT_MAIN and self.secondaries and tell:
            # The disconnects, then the call that closes (once the last
            # one went out).
            self.disc_left = LGT_DISCONNECT_REPEATS + 1
        elif had:
            self.pending = (LGT_ACT_CLOSE_SHARED, 0, 0)
        self.role, self.index = LGT_UNCONNECTED, 0
        self.secondaries, self.fwd_left, self.sreq = [], 0, None
        self.poll_i = self.poll_left = self.relay_next = 0
        self.marker_due = False
        self.locked = self.marker_heard = self.main_sync_off = False
        self._event()

    def action(self):
        a, self.pending = self.pending, None
        return a

    # -- pages --
    def _page1(self) -> bytes:
        # 7.4.9: brake, then auto, override the percentage.
        intensity = (LGT_INTENSITY_BRAKE if self._brake_shown()
                     else LGT_INTENSITY_AUTO if self._auto_shown()
                     else self.intensity if self.intensity_capable
                     else LGT_INTENSITY_INVALID)
        return encode_lgt_state(
            self.index, self.light_type, self.battery, self.mode,
            radar_supported=self.radar_supported, seq=self.seq,
            high_beam=self.high_beam, intensity=intensity)

    def _page2(self) -> bytes:
        return encode_lgt_caps(
            self.index, beam=self.beam, n_modes=self.n_modes(),
            battery_capacity=self.battery_capacity,
            n_secondaries=LGT_MAX_SECONDARIES, focus_incapable=True,
            intensity_capable=self.intensity_capable, std_modes=self.std_modes,
            auto_intensity=self.auto_intensity, sync_brake=self.sync_brake,
            light_types=1 << self.light_type)

    def _page_for(self, page: int, desc: int):
        i = self.ident
        if page == PAGE_LGT_STATE:
            return self._page1()
        if page == PAGE_LGT_CAPS:
            return self._page2()
        if page == PAGE_LGT_MODE:
            return self._mode_page(desc)
        if page == PAGE_LGT_MFR:
            return encode_lgt_mfr(self.index, i["hw_revision"],
                                  i["manufacturer_id"], i["model_number"])
        if page == PAGE_LGT_PRODUCT:
            return encode_lgt_product(self.index, i["sw_supplemental"],
                                      i["sw_main"], i["serial_number"])
        if page == 80:
            return encode_common_80(i["hw_revision"], i["manufacturer_id"],
                                    i["model_number"])
        if page == 81:
            return encode_common_81(i["sw_main"], i["serial_number"],
                                    i["sw_supplemental"])
        return None

    @staticmethod
    def _count(response: int) -> int:
        return (response & 0x7F) or LGT_REQUEST_DEFAULT

    def next(self) -> bytes:
        """Next 0x23 page; a 0xF9 in it assumes the frame goes out a message
        after the last tick (next_at says when)."""
        return self.next_at(_LGT_MSG_US)

    def _group_page(self, tx_us: int):
        try:
            return encode_lgt_group(self.cycle_pos(tx_us), self.group_domain,
                                    self.group_age & ~LGT_GROUP_RELAY & 0xFF,
                                    bool(self.group_age & LGT_GROUP_RELAY))
        except ValueError:
            return None

    def next_at(self, tx_us: int) -> bytes:
        """Next 0x23 page, the frame going out `tx_us` after the last tick."""
        self.m += 1
        if self.m % LGT_GROUP_EVERY == 0:
            self.group_due = True
        if self.role == LGT_MAIN and self.m - self.ctrl_last > self.timeout:
            self._to_unconnected(True)
        if self.event_left:
            self.event_left -= 1
            return self._page1()
        if self.req:
            self.req[2] -= 1
            body = self._page_for(self.req[0], self.req[1])
            if self.req[2] == 0:
                self.req = None
            if body is not None:
                return body
            self.req = None
        if self.group_due:
            # One rotation slot every 8th message, owed (not dropped) while
            # page 1 events and requests go first.
            self.group_due = False
            if self.group_role() != LGT_SYNC_OFF and self.group_domain:
                body = self._group_page(tx_us)
                if body is not None:
                    return body
        while True:
            s = self.slot
            self.slot = 0 if self.slot + 1 > 4 else self.slot + 1
            if s == 0:
                return self._page1()
            if s == 1:
                return self._page2()
            if s in (2, 3):
                return self._page_for(80 + s - 2, 0)
            if self.role == LGT_MAIN:
                for _ in range(len(self.secondaries)):
                    sec = self.secondaries[self.relay_next]
                    self.relay_next = (self.relay_next + 1) % len(self.secondaries)
                    if sec[1] is not None:
                        return sec[1]

    # -- commands --
    def _type_matches(self, t: int) -> bool:
        return (t == LGT_CMD_TYPE_ANY or t == self.light_type
                or (t == 3 and self.light_type in (4, 5)))

    def _apply_settings(self, s: dict) -> bool:
        if s["mode"] and not self.mode_supported(s["mode"]):
            return False
        if self._type_matches(s["light_type"]) and (s["sub_index"] == 0
                                                     or s["all_sublights"]):
            if s["beam"] == LGT_BEAM_OFF:
                self._set_mode(0)
            else:
                if s["mode"]:
                    self._set_mode(s["mode"])
                if self.beam and s["beam"] != LGT_BEAM_KEEP:
                    self.high_beam = s["beam"] == 3
            if (self.intensity_capable and s["adjust_intensity"]
                    and s["adjustment"] <= 100 and not self._unlit(self.mode)):
                self.intensity = s["adjustment"]
                # A rider's chosen level ends auto (unless this same command
                # turns auto on).
                self.auto_on = False
            # 7.18.6: 1 disable, 2 enable; 0 and the reserved 3 leave it.
            if self.auto_intensity and s["auto_setting"] == 1:
                self.auto_on = False
            elif self.auto_intensity and s["auto_setting"] == 2:
                self.auto_on = True
            # 7.18.7: 1 force a brake event, 2 cancel it. A light that is off
            # stays dark: a force then does nothing.
            if self.sync_brake and s["brake_setting"] == 1 and self.mode:
                self._set_override(LGT_OVR_BRAKE, LGT_LEVEL_HIGH, self.brake_timeout_ms)
            elif self.sync_brake and s["brake_setting"] == 2:
                self._set_override(LGT_OVR_BRAKE, LGT_LEVEL_OFF, 0)
            self._output()
        self.seq = s["seq"]
        self._event()
        return True

    def _connect_state(self, state: int) -> None:
        mode = self.mode
        if state == 1:
            mode = 0
        elif state == 2:
            mode = 6 if self.mode_supported(6) else 7 if self.mode_supported(7) \
                else mode
        elif state == 3:
            mode = next((i for i in range(1, 6) if self.mode_supported(i)), mode)
        if mode != self.mode:
            self._set_mode(mode)
            self._output()

    def _rx_connect(self, body: bytes) -> bool:
        c = decode_lgt_connect(body)
        idx = c["light_index"]
        if self.disc_left:
            return False
        if idx == LGT_INDEX_NO_CHANGE:
            if self.role != LGT_UNCONNECTED:
                return False
        elif idx == LGT_INDEX_MAIN:
            n = 0 if c["n_secondaries"] == 0xFF else c["n_secondaries"]
            if (self.role == LGT_SECONDARY
                    or (self.role == LGT_MAIN and n < len(self.secondaries))
                    or n > LGT_MAX_SECONDARIES):
                return False
            if self.role == LGT_UNCONNECTED:
                self.role, self.index = LGT_MAIN, 1
            if n > len(self.secondaries):
                if not self.secondaries:
                    self.poll_i = n - 1
                    self.pending = (LGT_ACT_OPEN_SHARED_MASTER, self.device_number,
                                    (self.trans_type & 0xF0) | LGT_SHARED_TT_LSN)
                self.secondaries += [[i + 2, None, 0, 0, False] + [c["controller_id"]] * 3
                                     for i in range(len(self.secondaries), n)]
        elif 2 <= idx <= LGT_INDEX_MAX:
            if self.role == LGT_MAIN:
                sec = self._find_sec(idx)
                if sec is None:
                    return False
                self._forward(body, True)
                if c["state"]:
                    sec[3] = 0
                self.seq = c["controller_id"]
                self._event()
                return True
            if self.role == LGT_SECONDARY and idx != self.index:
                return False
            if self.role == LGT_UNCONNECTED:
                if not c["main_device"] or not c["main_trans"]:
                    return False
                self.role, self.index = LGT_SECONDARY, idx
                # Group sync waits LGT_FOREIGN_MSGS for a marker before it
                # takes the main for a foreign one.
                self.marker_tick = self.tick_n
                self.main_device, self.main_trans = c["main_device"], c["main_trans"]
                self.pending = (LGT_ACT_OPEN_SHARED_SLAVE, c["main_device"],
                                c["main_trans"])
        else:
            return False
        self.controller_id = self.seq = c["controller_id"]
        self._connect_state(c["state"])
        self._event()
        return True

    def _find_sec(self, index: int):
        # Index 0 is a free slot, never a secondary's.
        return next((s for s in self.secondaries if index and s[0] == index), None)

    def _forward(self, body: bytes, acked: bool) -> None:
        self.fwd, self.fwd_acked = lgt_to_shared(body), acked
        self.fwd_left = 1 if acked else 2

    def _keep_settings(self, s: dict, sec) -> None:
        if sec is not None:
            sec[3], sec[7] = 0, s["seq"]
            return
        # A brake alone is not repeated.
        keep = s["mode"] or s["beam"] or s["adjust_intensity"] or s["auto_setting"]
        if keep:
            self.again = self.fwd[:5] + bytes([self.fwd[5] & ~0x0C & 0xFF]) + self.fwd[6:]
            self.again_sm = self.sm
        for sec in self.secondaries:
            if keep:
                sec[3], sec[4] = LGT_REPEAT_TRIES, False
                if sec[7] != s["seq"]:
                    sec[6] = sec[7]
            sec[7] = s["seq"]

    def _check_repeat(self, sec, b: bytes) -> None:
        seq = b[4]
        if not sec[3]:
            return
        if seq == self.again[3] or seq not in (*sec[5:8], self.controller_id):
            sec[3] = 0                   # shown, or news such as a press on the light
        elif not self.fwd_left:
            sec[4] = True                # a number from before the command

    def _rx_settings(self, body: bytes) -> bool:
        s = decode_lgt_settings(body)
        if (s["mode"] and not self.mode_supported(s["mode"])
                and (self.role != LGT_MAIN or s["light_index"] == 1)):
            return False
        if self.role == LGT_MAIN:
            if s["light_index"] == 0:
                self._forward(body, False)
                self._keep_settings(s, None)
                if not self._apply_settings(s):
                    self.seq = s["seq"]
                    self._event()
                return True
            if s["light_index"] == 1:
                return self._apply_settings(s)
            sec = self._find_sec(s["light_index"])
            if sec is None:
                return False
            self._forward(body, True)
            self._keep_settings(s, sec)
            self.seq = s["seq"]
            self._event()
            return True
        if s["light_index"] not in (0, self.index):
            return False
        return self._apply_settings(s)

    def _rx_disconnect(self, body: bytes, shared: bool) -> bool:
        d = decode_lgt_disconnect(body)
        idx = d["light_index"]
        if self.role == LGT_UNCONNECTED:
            return False
        if self.role == LGT_SECONDARY:
            if idx not in (0, self.index):
                return False
            self._to_unconnected(False)
            self.seq = d["controller_id"]
            return True
        if shared:
            return False
        if idx in (0, 1):
            self._to_unconnected(True)
            self.seq = d["controller_id"]
            return True
        sec = self._find_sec(idx)
        if sec is None:
            return False
        self._forward(body, True)
        sec[0], sec[1] = 0, None
        self.seq = d["controller_id"]
        self._event()
        return True

    def _rx_request(self, body: bytes, shared: bool) -> bool:
        r = decode_lgt_request(body)
        if "requested_page" not in r:
            return False
        if (r["light_index"] not in (0xFF, self.index)
                or self._page_for(r["requested_page"], r["descriptor1"]) is None):
            return False
        req = [r["requested_page"], r["descriptor1"], self._count(r["response"])]
        if shared:
            self.sreq = req
        else:
            self.req = req
        return True

    def rx(self, body: bytes) -> bool:
        """A controller page on the broadcast channel. True when acted on."""
        self.ctrl_last = self.m
        if body[0] == PAGE_LGT_CONNECT:
            return self._rx_connect(body)
        if body[0] == PAGE_LGT_SETTINGS:
            return self._rx_settings(body)
        if body[0] == PAGE_LGT_DISCONNECT:
            return self._rx_disconnect(body, False)
        if body[0] == PAGE_COMMON_REQUEST:
            return self._rx_request(body, False)
        if body[0] == LGT_PAGE_GROUP_CMD:
            return self._rx_group_cmd(body)
        return body[0] == PAGE_LGT_MAIN_ID

    def _rx_group_cmd(self, body: bytes) -> bool:
        c = decode_lgt_group_cmd(body)
        if c is None:
            return False
        # Built without group sync: ignored (no echo). A main takes it for
        # its network (the marker carries it); nobody for another light.
        if not self.group_sync or c["index"] not in (0, self.index):
            return False
        self.rider_sync_off = not c["on"]
        self.seq = c["seq"]
        self._event()
        return True

    # -- shared channel --
    def next_shared(self):
        """(body in shared layout, acked) or None without a shared channel."""
        if self.role == LGT_SECONDARY:
            if self.sreq:
                self.sreq[2] -= 1
                body = self._page_for(self.sreq[0], self.sreq[1])
                if self.sreq[2] == 0:
                    self.sreq = None
                if body is not None:
                    return lgt_to_shared(body), False
                self.sreq = None
            return lgt_to_shared(self._page1()), False
        if self.disc_left:
            self.disc_left -= 1
            if self.disc_left == 0:
                # The last Disconnect's EVENT_TX: it went out; close now.
                self.pending = (LGT_ACT_CLOSE_SHARED, 0, 0)
                return None
            return lgt_to_shared(encode_lgt_disconnect(0, self.controller_id)), False
        if self.role != LGT_MAIN or not self.secondaries:
            return None
        self.sm += 1
        if self.sm % LGT_PHASE_EVERY == 0:
            self.marker_due = True
        if self.fwd_left:                # the marker waits, never dropped
            self.fwd_left -= 1
            return self.fwd, self.fwd_acked
        if self.marker_due:
            return self._marker(), False
        if not self.secondaries[self.poll_i][0]:
            self.poll_left = 0           # disconnected mid-round
        if self.poll_left == 0:
            n = len(self.secondaries)
            for _ in range(n):
                self.poll_i = (self.poll_i + 1) % n
                if self.secondaries[self.poll_i][0]:
                    break
            else:
                return self._marker(), False
            sec = self.secondaries[self.poll_i]
            sec[2] = min(sec[2] + 1, 0xFF)
            if sec[2] > LGT_MISSED_ROUNDS:
                sec[1] = None
            self.poll_left = 2
            if sec[3] and sec[4] and self.sm - self.again_sm <= LGT_REPEAT_MSGS:
                sec[3], sec[4] = sec[3] - 1, False
                return bytes([sec[0]]) + self.again[1:], False
        self.poll_left -= 1
        return lgt_to_shared(encode_lgt_request(self.secondaries[self.poll_i][0],
                                                PAGE_LGT_STATE, 0xFF, 0x01)), False

    def _marker(self) -> bytes:
        """The count of the message this frame goes out in: one past the
        tick before this call."""
        self.marker_due = False
        sub = (self.phase_cnt * 256 + LGT_MSG_COUNTS // 2) // LGT_MSG_COUNTS
        count = self.tick_n + 1 - self.phase_origin
        if sub == 256:
            sub, count = 0, count + 1
        return encode_lgt_phase(self.mode, count & 0xFFFF, self.rider_sync_off, sub)

    def rx_shared(self, body: bytes) -> bool:
        if self.role == LGT_MAIN:
            b = lgt_from_shared(body)
            sec = self._find_sec(b[1])
            if b[0] != PAGE_LGT_STATE or sec is None:
                return False
            self._check_repeat(sec, b)
            sec[1], sec[2], sec[5] = b, 0, b[4]
            return True
        if self.role != LGT_SECONDARY:
            return False
        ph = decode_lgt_phase(body)
        if ph is not None:
            # This message is already counted; any mode, the latest wins.
            cnt = (ph["sub"] * LGT_MSG_COUNTS + 128) // 256
            ahead = (_s16(self.tick_n - self.phase_origin - ph["net_count"]) * LGT_MSG_COUNTS
                     + self.phase_cnt - cnt)
            if (self.locked and LGT_MARKER_JITTER < ahead < LGT_SYNC_CYCLE // 2
                    and self._pattern() is not None):
                # Ahead: hold lit segments rather than jump back over a dark
                # one. Within a marker's jitter, set.
                self.hold_left = ahead
            else:
                self.phase_origin = _u32(self.tick_n - ph["net_count"])
                self.phase_cnt = cnt
                self.hold_left = 0
            self.corr_set, self.drift = False, 0      # the marker's phase wins
            self.locked = self.marker_heard = True
            self.marker_tick = self.tick_n
            self.main_sync_off = ph["sync_off"]
            return True
        b = lgt_from_shared(body)
        if b[0] == PAGE_LGT_SETTINGS:
            return self._rx_settings(b)
        if b[0] == PAGE_LGT_DISCONNECT:
            return self._rx_disconnect(b, True)
        if b[0] == PAGE_COMMON_REQUEST:
            return self._rx_request(b, True)
        return False

    def shared_lost(self) -> None:
        if self.role == LGT_SECONDARY:
            self._to_unconnected(False)

    def set_battery(self, level: int) -> None:
        if 1 <= level <= 7 and level != self.battery:
            self.battery = level
            self._event()

    # -- pattern clock --
    @staticmethod
    def _ticks_us(ticks: int) -> int:
        return ticks * _LGT_MSG_US_NUM // _LGT_MSG_US_DEN

    def _pattern(self):
        """(desc, n, seg_us) of a defined pattern, None for off, steady, random."""
        d = self.mode_desc(self.mode) if self.mode else None
        if d is None or d["pattern"] != LGT_PATTERN_DEFINED:
            return None
        n = lgt_mode_segments(d["seg"])
        seg_us = d["segment_10ms"] * 10000
        return (d, n, seg_us) if n and seg_us else None

    def _base_us(self) -> int:
        return (self._ticks_us((self.tick_n - self.phase_origin) & 0xFFFF)
                + _lgt_cnt_us(self.phase_cnt))

    def _held_us(self, d, n, seg_us, us) -> int:
        """Of the first `us` after the last tick, what a hold keeps the
        pattern still: only while lit, within the hold and the budget."""
        allow = _lgt_cnt_us(min(self.hold_left, self.hold_budget))
        period = seg_us * n
        p = self._base_us()
        held = 0
        k = 0
        while k < 2 * n + 2 and us > 0 and held < allow:
            q = p % period
            if d["seg"][q // seg_us] != LGT_LEVEL_OFF:
                h = min(us, allow - held)
                held += h
                us -= h
            else:
                adv = min(us, seg_us - q % seg_us)
                p += adv
                us -= adv
            k += 1
        return held

    def tick(self) -> None:
        if self.hold_left > 0:
            # Commit what the last message held, so the marker and 0xF9
            # carry the light's phase; a mode with no phase takes it all.
            c = self.hold_left
            pat = self._pattern()
            if pat is not None:
                # Rounded down and 2 us short: a hold frozen at a flash's
                # first instant leaves the position inside the flash.
                h = self._held_us(*pat, _LGT_MSG_US)
                c = (max(h - 2, 0) * 512) // 15625
                c = min(c, self.hold_left, self.hold_budget)
                if c > 0 and self.hold_budget == LGT_HOLD_BUDGET:
                    # First use of a full budget: its cycle starts.
                    self.refill_tick = self.tick_n
                self.hold_budget -= c
                self.held_cycle += c
            self._shift_phase(-c)
            self.hold_left -= c
            if self.hold_left < 2:
                self.hold_left = 0                 # the rounding's last 60 us
        if self.corr_set:
            # A group correction, from this message's first instant.
            self.corr_set = False
            self.hold_left = 0
            if self.corr < 0 and self._pattern() is not None:
                self.hold_left = -self.corr
            else:
                self._shift_phase(self.corr)
        if self.drift:
            c, self.drift = self.drift, 0
            if c < 0 and self._pattern() is not None:
                self.hold_left += -c
            elif c > 0 and self.hold_left > 0:
                off = min(c, self.hold_left)
                self.hold_left -= off
                self._shift_phase(c - off)
            else:
                self._shift_phase(c)
        self.tick_n += 1
        dark = has_dark = False
        since = _u32(self.tick_n - self.refill_tick)
        pat = self._pattern()
        if pat is not None:
            has_dark = any(pat[0]["seg"][i] == LGT_LEVEL_OFF for i in range(pat[1]))
            dark = self.level(0)[0] == LGT_LEVEL_OFF
        # The budget comes back at a dark tick once 16 messages have passed
        # since it was first spent; never dark at a tick: after 4 cycles.
        if (since >= 4 * LGT_HOLD_CYCLE_MSGS
                or (since >= LGT_HOLD_CYCLE_MSGS and (dark or not has_dark))):
            self.held_max = max(self.held_max, self.held_cycle)
            self.held_cycle = 0
            self.hold_budget = LGT_HOLD_BUDGET
            self.refill_tick = self.tick_n
        d = self.mode_desc(self.mode) if self.mode else None
        if (d and d["duration_s"] and self._ticks_us(self.tick_n - self.mode_start)
                >= d["duration_s"] * 1000000):
            intensity = self.prev_intensity
            self._set_mode(self.prev_mode)
            self.intensity = intensity
            self._output()
            self._event()
        # Overrides run out at a tick.
        was = self._brake_shown()
        for i in range(LGT_OVERRIDES):
            if self.ovr_left[i] and self.ovr_left[i] != LGT_OVR_UNTIL_CLEARED:
                self.ovr_left[i] -= 1
        if self._brake_shown() != was:
            self._event()

    def level(self, us: int = 0):
        """(level, segment) `us` after the last tick; a hold keeps a lit
        segment on for longer."""
        d = self.mode_desc(self.mode) if self.mode else None
        if d is None or self._unlit(self.mode):
            return LGT_LEVEL_OFF, 0
        if d["pattern"] == LGT_PATTERN_STEADY:
            return (d["seg"][0] or LGT_LEVEL_HIGH), 0
        if d["pattern"] != LGT_PATTERN_DEFINED:
            return LGT_LEVEL_HIGH, 0
        n = lgt_mode_segments(d["seg"])
        seg_us = d["segment_10ms"] * 10000
        if not n or not seg_us:
            return LGT_LEVEL_OFF, 0
        held = self._held_us(d, n, seg_us, us) if self.hold_left > 0 else 0
        pos = (self._base_us() + us - held) % (seg_us * n)
        return d["seg"][pos // seg_us], pos // seg_us

    # -- overrides --
    def overrides(self) -> int:
        """Active override sources as a bit mask (bit = source), 0 in mode 0."""
        if self.mode == 0:
            return 0                             # off stays dark
        return sum(1 << i for i in range(LGT_OVERRIDES) if self.ovr_left[i])

    def output(self, us: int = 0) -> int:
        """What the LED shows `us` after the last tick: the brighter of the
        pattern (level()) and every active override; the pattern alone in
        mode 0 (off stays dark)."""
        lvl = self.level(us)[0]
        if self.mode == 0:
            return lvl
        for i in range(LGT_OVERRIDES):
            if self.ovr_left[i] and self.ovr_level[i] > lvl:
                lvl = self.ovr_level[i]
        return lvl

    def override(self, src: int, level: int, ms: int) -> None:
        """Set source `src` (LGT_OVR_*) to `level` for `ms` (rounded up to
        whole messages; LGT_OVR_UNTIL_CLEARED: until cleared), or clear it
        with level OFF or ms 0. ValueError (C: -EINVAL) for a bad source or
        level. Either brake source makes page 1 say 0xFD while the light is on."""
        if (not 0 <= src < LGT_OVERRIDES or not 0 <= level <= LGT_LEVEL_HIGH
                or not 0 <= ms <= 0xFFFF):
            raise ValueError("override source 0-3, level 0-3, ms 0-65535")
        self._set_override(src, level, ms)

    # -- group sync glue (radiant_light_sync.h) --
    def cycle_pos(self, us: int = 0) -> int:
        """Position in the 2 s cycle, in counts, `us` after the last tick."""
        run = us
        if self.hold_left > 0:
            pat = self._pattern()
            if pat is not None:
                run -= self._held_us(*pat, us)
        return (((self.tick_n - self.phase_origin) & 0xFFFF) * LGT_MSG_COUNTS
                + self.phase_cnt + _lgt_us_cnt(run)) & 0xFFFF

    def group_role(self) -> int:
        if not self._group_on() or self.mode == 0:
            return LGT_SYNC_OFF
        if (self.role == LGT_SECONDARY
                and _u32(self.tick_n - self.marker_tick) < LGT_FOREIGN_MSGS):
            # Following its RadiANT main; or just connected, waiting to
            # learn whether the main sends markers.
            return (LGT_SYNC_OFF if not self.marker_heard or self.main_sync_off
                    else LGT_SYNC_FOLLOW)
        return LGT_SYNC_LEAD

    def group_set(self, domain: int, age_byte: int) -> None:
        self.group_domain, self.group_age = domain, age_byte

    def group_correct(self, counts: int) -> None:
        """Move the phase by `counts` at the next tick (replacing one not yet
        applied): back is held out of lit segments (no dark segment grows);
        forward, or a mode with no phase, at once."""
        self.corr, self.corr_set = counts, True

    def group_drift(self, counts: int) -> None:
        """A drift step (radiant_light_sync's rate), added at the next tick."""
        self.drift += counts

    def group_busy(self) -> bool:
        """A hold over LGT_SYNC_SMALL being absorbed, or one about to start."""
        return (self.hold_left > LGT_SYNC_SMALL
                or (self.corr_set and self.corr < -LGT_SYNC_SMALL
                    and self._pattern() is not None))

LGT_CTRL_KEEPALIVE_MS = 20000     # 5.2.4: at least every 30 s
LGT_CTRL_KEEPALIVE_MAX_MS = 29000
LGT_CTRL_CONFIRM_MS = 2000
LGT_CTRL_TRIES = 4
LGT_CTRL_CONNECT, LGT_CTRL_SETTINGS, LGT_CTRL_DISCONNECT = "connect", "settings", "disconnect"
LGT_CTRL_GROUP_SYNC = "group_sync"
LGT_CTRL_OK, LGT_CTRL_FAILED, LGT_CTRL_LOST = "ok", "failed", "lost"
LGT_CTRL_ROLE_MAIN, LGT_CTRL_ROLE_SECONDARY = 1, 2
LGT_RSSI_NONE = -128
LGT_NET_MAX = 16
LGT_NET_SETTLE_MS = 5000               # 5.2.2.2: "at least 5 seconds"
LGT_NET_DEFAULT_SECONDARIES = 4        # 5.2.3.1
LGT_PLAN_NONE, LGT_PLAN_FORM, LGT_PLAN_JOIN, LGT_PLAN_ASK_MAIN, LGT_PLAN_WAIT = (
    "none", "form", "join", "ask_main", "wait")


class LightController:
    """A controller for one light (L2), the mirror of
    radiant_light_controller.c: rx() each page from the light, next(now_ms)
    for a frame to send ACKNOWLEDGED (bytes or None), tx_result(ok, now_ms)
    for that transfer's event. Finished commands are appended to `done` as
    (command, result). Same rules, order and numbers as the C controller."""

    def __init__(self, controller_id: int, now_ms: int = 0, *, keepalive_ms=0,
                 confirm_ms=0, tries=0):
        for name, v, top in (("controller id", controller_id, 0xFF),
                             ("keep-alive", keepalive_ms, LGT_CTRL_KEEPALIVE_MAX_MS),
                             ("confirm", confirm_ms, 0xFFFFFFFF), ("tries", tries, 0xFF)):
            if not 0 <= v <= top:
                raise ValueError(f"{name} {v} out of range")
        self.controller_id = controller_id
        self.keepalive_ms = keepalive_ms or LGT_CTRL_KEEPALIVE_MS
        self.confirm_ms = confirm_ms or LGT_CTRL_CONFIRM_MS
        self.tries = tries or LGT_CTRL_TRIES
        if self.keepalive_ms <= self.confirm_ms:
            raise ValueError("keep-alive not above the confirm time")
        self.device_number = self.trans_type = 0
        self.state = None                  # last own page 1, decoded
        self.connected = False
        self.role = 0                      # LGT_CTRL_ROLE_*, once connected
        self.own_index = 0                 # index this light's own page 1 carries
        self.target = 0                    # light index that must echo the command
        self.n_secondaries = 0             # main: count of its last confirmed Connect
        self.max_secondaries = 0           # page 2: how many it can poll, 0 unknown
        self.seen_main = False             # index 1 heard here since its last index 0
        self.next_seq = 0
        self.cmd = None
        self.body = b""
        self.seq = 0
        self.sends = 0
        self.send_now = False
        self.t_sent = 0
        self.tx = None                     # "cmd" / "keepalive" until tx_result
        self.t_tx = 0
        self.last_tx = now_ms & 0xFFFFFFFF
        self.done = []

    @staticmethod
    def _due(now: int, since: int, ms: int) -> bool:
        return (now - since) & 0xFFFFFFFF >= ms

    def set_light(self, device_number: int, trans_type: int) -> None:
        if not 1 <= device_number <= 0xFFFF or not 0 <= trans_type <= 0xFF:
            raise ValueError("device number 1-65535, trans type 0-255")
        self.device_number, self.trans_type = device_number, trans_type

    def busy(self) -> bool:
        return self.cmd is not None

    def _start(self, cmd: str, body: bytes) -> None:
        if self.cmd is not None:
            raise RuntimeError("busy")
        self.cmd, self.body, self.sends, self.send_now = cmd, body, 0, True

    def _connect_to(self, state, index, n_field, main_device, main_trans):
        if self.cmd is not None:
            raise RuntimeError("busy")
        if not self.device_number:
            raise RuntimeError("no light")
        if self.state is None:
            raise RuntimeError("no page 1 yet")  # 7.17.6: send its own type
        body = encode_lgt_connect(
            index, self.controller_id, main_device,
            (main_trans & 0xF0) | LGT_SHARED_TT_LSN, n_secondaries=n_field,
            state=state, light_type=self.state["light_type"])
        self.target = index
        self._start(LGT_CTRL_CONNECT, body)

    def connect_main(self, state: int = 0, n_secondaries: int = 0) -> None:
        """Index 1 with the number of secondaries it polls, 0-62 (0 is sent
        as 0xFF); a higher number later grows the network (5.2.6.1)."""
        if (not 0 <= state <= 3 or not 0 <= n_secondaries <= 62
                or self.role == LGT_CTRL_ROLE_SECONDARY
                or (self.role == LGT_CTRL_ROLE_MAIN and n_secondaries < self.n_secondaries)
                or (self.max_secondaries and n_secondaries > self.max_secondaries)):
            # A network only grows (5.2.6.1), and a light refuses more than
            # it can poll, both without changing page 1, which shows our ID.
            raise ValueError("connect state 0-3, secondaries 0-62 within page 2's "
                             "count and not fewer than now, not a secondary")
        self._connect_to(state, LGT_INDEX_MAIN, n_secondaries or 0xFF,
                         self.device_number, self.trans_type)

    def connect_secondary(self, state: int, index: int, main_device: int,
                          main_trans_type: int) -> None:
        """On the secondary's own channel: index 2-63 and the main light's
        channel ID (its BROADCAST trans type). No keep-alive follows."""
        if (not 0 <= state <= 3 or not 2 <= index <= LGT_INDEX_MAX
                or not 1 <= main_device <= 0xFFFF or not 0 <= main_trans_type <= 0xFF
                or self.role == LGT_CTRL_ROLE_MAIN):
            raise ValueError("connect state 0-3, index 2-63, main device, not a main")
        self._connect_to(state, index, 0xFF, main_device, main_trans_type)

    def connect(self, state: int = 0) -> None:
        self.connect_main(state, 0)

    def settings(self, light_index: int = 0, **kw) -> None:
        if (not 0 <= light_index <= LGT_INDEX_MAX
                or (light_index > LGT_INDEX_MAIN and self.role != LGT_CTRL_ROLE_MAIN
                    and light_index != self.own_index)
                or (light_index == LGT_INDEX_MAIN and self.role == LGT_CTRL_ROLE_SECONDARY)):
            # Another light's index needs the main light to forward it.
            raise ValueError("light index 0, own, or a secondary's on a main")
        if self.cmd is not None:
            raise RuntimeError("busy")
        if self.state is None:
            # No page 1 yet: _new_seq() cannot step past the light's echo,
            # and an old echo of the same number would confirm a command
            # that never arrived.
            raise RuntimeError("no page 1 yet")
        seq = self._new_seq()
        body = encode_lgt_settings(light_index, self.controller_id, seq, **kw)
        self._use_seq(seq)
        self.target = light_index if light_index >= 2 and light_index != self.own_index else 0
        self._start(LGT_CTRL_SETTINGS, body)

    def _new_seq(self) -> int:
        """7.18: a new number per command, 255 invalid, never the one page 1
        shows now; taken by _use_seq() once the command encodes."""
        seq = 0 if self.next_seq == LGT_SEQ_UNINIT else self.next_seq
        if self.state is not None and seq == self.state["seq"]:
            seq = (seq + 1) % LGT_SEQ_UNINIT
        return seq

    def _use_seq(self, seq: int) -> None:
        self.seq = seq
        self.next_seq = (seq + 1) % LGT_SEQ_UNINIT

    def group_sync(self, on: bool) -> None:
        """RadiANT page 0xFA, group sync across riders on or off, to this
        light: its own index once connected (1 on a main: the whole network),
        else 0. Confirmed by its own page 1 echoing seq, as Light Settings;
        a light without group sync never echoes, so it fails after its tries.
        Refused (C: -EAGAIN) until the light's page 1 has been heard."""
        if self.cmd is not None:
            raise RuntimeError("busy")
        if self.state is None:
            raise RuntimeError("no page 1 yet")   # as settings()
        seq = self._new_seq()
        body = encode_lgt_group_cmd(self.own_index if self.role else 0, seq, on)
        self._use_seq(seq)
        self.target = 0
        self._start(LGT_CTRL_GROUP_SYNC, body)

    def disconnect(self) -> None:
        body = encode_lgt_disconnect(0, self.controller_id)
        if self.cmd is not None:
            raise RuntimeError("busy")
        self.target = 0
        self._start(LGT_CTRL_DISCONNECT, body)

    def _finish(self, result: str) -> None:
        self.done.append((self.cmd, result))
        self.cmd, self.send_now = None, False

    def _confirms(self, st: dict, own: bool) -> bool:
        if self.cmd == LGT_CTRL_CONNECT:
            return (own and st["light_index"] == self.target
                    and st["seq"] == self.controller_id)
        if self.cmd in (LGT_CTRL_SETTINGS, LGT_CTRL_GROUP_SYNC):
            if self.target == 0:
                return own and st["seq"] == self.seq
            return not own and st["light_index"] == self.target and st["seq"] == self.seq
        if self.cmd == LGT_CTRL_DISCONNECT:
            return own and st["light_index"] == 0
        return False

    def _own_page(self, index: int) -> bool:
        if index <= LGT_INDEX_MAIN:
            return self.role != LGT_CTRL_ROLE_SECONDARY or index == 0
        if self.role == 0:
            return not self.seen_main
        return index == self.own_index

    def _unconnected(self) -> None:
        self.connected, self.role, self.own_index, self.n_secondaries = False, 0, 0, 0

    def rx(self, body: bytes, now_ms: int) -> None:
        if len(body) != 8:
            return
        if body[0] == PAGE_LGT_CAPS:         # never relayed (7.3.3): its own
            self.max_secondaries = decode_lgt_caps(body)["n_secondaries"]
            return
        if body[0] != PAGE_LGT_STATE:
            return
        st = decode_lgt_state(body)
        own = self._own_page(st["light_index"])
        if own:
            self.state = st
            if st["light_index"] == LGT_INDEX_MAIN:
                self.seen_main = True
            elif st["light_index"] == 0:
                self.seen_main = False
        if self.cmd is not None and self.sends and self._confirms(st, own):
            if self.cmd == LGT_CTRL_CONNECT:
                self.connected, self.own_index = True, self.target
                if self.target == LGT_INDEX_MAIN:
                    self.role = LGT_CTRL_ROLE_MAIN
                    self.n_secondaries = 0 if self.body[2] == 0xFF else self.body[2]
                else:
                    self.role = LGT_CTRL_ROLE_SECONDARY
            elif self.cmd == LGT_CTRL_DISCONNECT:
                self._unconnected()
            self._finish(LGT_CTRL_OK)
            return
        if own and self.connected and st["light_index"] == 0:
            self._unconnected()

    def next(self, now_ms: int):
        now_ms &= 0xFFFFFFFF
        if self.tx is not None:
            if not self._due(now_ms, self.t_tx, self.confirm_ms):
                return None
            self.tx_result(False, now_ms)
        if (self.cmd is not None and not self.send_now
                and self._due(now_ms, self.t_sent, self.confirm_ms)):
            self.send_now = True
        if self.cmd is not None and self.send_now:
            if self.sends >= self.tries:
                self._finish(LGT_CTRL_FAILED)
                return None
            self.sends += 1
            self.send_now = False
            self.t_sent = self.t_tx = self.last_tx = now_ms
            self.tx = "cmd"
            return self.body
        if (self.connected and self.role == LGT_CTRL_ROLE_MAIN and self.cmd is None
                and self._due(now_ms, self.last_tx, self.keepalive_ms)):
            self.tx = "keepalive"
            self.t_tx = self.last_tx = now_ms
            return encode_lgt_main_id(self.device_number, self.trans_type)
        return None

    def tx_result(self, ok: bool, now_ms: int) -> None:
        if self.tx == "cmd" and not ok and self.cmd is not None:
            self.send_now = True
        elif self.tx == "keepalive" and not ok:
            self.last_tx = (now_ms - (self.keepalive_ms - self.confirm_ms)) & 0xFFFFFFFF
        self.tx = None

    def lost(self) -> None:
        self._unconnected()
        self.state, self.tx, self.seen_main, self.max_secondaries = None, None, False, 0
        if self.cmd is not None:
            self._finish(LGT_CTRL_LOST)


def lgt_net_plan(seen: list, now_ms: int) -> dict:
    """What to do with the lights a scan found (5.2.2, 5.2.3.1), the mirror
    of radiant_light_net_plan(). `seen`: dicts with light_index, rssi
    (LGT_RSSI_NONE unknown), max_secondaries (0 unknown) and changed_ms.
    Returns {"kind", "main", "secondary"} with list positions."""
    if len(seen) > LGT_NET_MAX:
        raise ValueError(f"more than {LGT_NET_MAX} lights")
    plan = {"kind": LGT_PLAN_NONE, "main": 0, "secondary": []}
    if not seen:
        return plan
    now_ms &= 0xFFFFFFFF

    def cap(l):
        return l["max_secondaries"] or LGT_NET_DEFAULT_SECONDARIES

    def strongest(need, need_cap):
        best = None
        for i, l in enumerate(seen):
            if need_cap and cap(l) < need:
                continue
            if best is None or l["rssi"] > seen[best]["rssi"]:
                best = i
        return best

    connected = [i for i, l in enumerate(seen) if l["light_index"]]
    settling = any((now_ms - l["changed_ms"]) & 0xFFFFFFFF < LGT_NET_SETTLE_MS
                   for l in seen)
    if not connected:
        m = strongest(len(seen) - 1, True)
        if m is None:
            m = strongest(0, False)
        plan.update(kind=LGT_PLAN_FORM, main=m,
                    secondary=[i for i in range(len(seen)) if i != m][:cap(seen[m])])
        return plan
    if len(connected) < len(seen) and settling:
        plan["kind"] = LGT_PLAN_WAIT
        return plan
    mains = [i for i in connected if seen[i]["light_index"] == LGT_INDEX_MAIN]
    if mains:
        plan.update(kind=LGT_PLAN_JOIN, main=mains[0])
    else:
        plan.update(kind=LGT_PLAN_ASK_MAIN, main=connected[0])
    return plan


_LGT_DECODERS = {
    0x00: decode_lgt_opaque,
    PAGE_LGT_STATE: decode_lgt_state,
    PAGE_LGT_CAPS: decode_lgt_caps,
    PAGE_LGT_SUB_STATE: decode_lgt_sub_state,
    PAGE_LGT_SUB_CAPS: decode_lgt_sub_caps,
    PAGE_LGT_MODE: decode_lgt_mode,
    PAGE_LGT_SUB_MODES: decode_lgt_sub_modes,
    PAGE_LGT_UNDOCUMENTED_9: decode_lgt_opaque,
    PAGE_LGT_MFR: decode_lgt_mfr,
    PAGE_LGT_PRODUCT: decode_lgt_product,
    PAGE_LGT_MAIN_ID: decode_lgt_main_id,
    PAGE_LGT_SUPPLEMENT: decode_lgt_supplement,
    PAGE_LGT_DISCONNECT: decode_lgt_disconnect,
    PAGE_LGT_CONNECT: decode_lgt_connect,
    PAGE_LGT_SETTINGS: decode_lgt_settings,
    PAGE_LGT_DECIMATION: decode_lgt_decimation,
    PAGE_COMMON_REQUEST: decode_lgt_request,
}
_LGT_DECODERS.update({p: decode_lgt_opaque for p in range(0xF0, 0x100)})
_LGT_DECODERS[LGT_PAGE_GROUP] = _lgt_decode_group          # RadiANT group sync
_LGT_DECODERS[LGT_PAGE_GROUP_CMD] = _lgt_decode_group_cmd


def _lgt_kw(d: dict, *drop) -> dict:
    return {k: v for k, v in d.items() if k not in ("page", "shared") + drop}


def encode_lgt_page(d: dict) -> bytes:
    """Re-encode any dict a light decoder returned (broadcast layout)."""
    p = d["page"]
    if p == PAGE_LGT_STATE:
        return encode_lgt_state(**_lgt_kw(d))
    if p == PAGE_LGT_CAPS:
        return encode_lgt_caps(**_lgt_kw(d))
    if p == PAGE_LGT_SUB_STATE:
        return encode_lgt_sub_state(d["light_index"], d["sub"])
    if p == PAGE_LGT_SUB_CAPS:
        return encode_lgt_sub_caps(**_lgt_kw(d))
    if p == PAGE_LGT_MODE:
        return encode_lgt_mode(**_lgt_kw(d))
    if p == PAGE_LGT_SUB_MODES:
        return encode_lgt_sub_modes(**_lgt_kw(d))
    if p == PAGE_LGT_MFR:
        return encode_lgt_mfr(**_lgt_kw(d))
    if p == PAGE_LGT_PRODUCT:
        return encode_lgt_product(**_lgt_kw(d))
    if p == PAGE_LGT_MAIN_ID:
        return encode_lgt_main_id(**_lgt_kw(d))
    if p == PAGE_LGT_SUPPLEMENT:
        return encode_lgt_supplement(**_lgt_kw(d))
    if p == PAGE_LGT_DISCONNECT:
        return encode_lgt_disconnect(**_lgt_kw(d))
    if p == PAGE_LGT_CONNECT:
        return encode_lgt_connect(**_lgt_kw(d))
    if p == PAGE_LGT_SETTINGS:
        return encode_lgt_settings(**_lgt_kw(d))
    if p == PAGE_LGT_DECIMATION:
        return encode_lgt_decimation(**_lgt_kw(d))
    if p == PAGE_COMMON_REQUEST and "raw" not in d:
        return encode_lgt_request(**_lgt_kw(d))
    if p == LGT_PAGE_GROUP and "domain" in d:
        return encode_lgt_group(**_lgt_kw(d))
    if p == LGT_PAGE_GROUP_CMD and "seq" in d:
        return encode_lgt_group_cmd(**_lgt_kw(d))
    if "data" in d:
        return bytes([p]) + d["data"]
    raise ValueError(f"no light encoder for page {p:#x}")


_TYPE_DECODERS = {
    RD_DEVICE_TYPE: _RD_DECODERS,
    TRK_DEVICE_TYPE: _TRK_DECODERS,
    CTRL_DEVICE_TYPE: _CTRL_DECODERS,
    RDR_DEVICE_TYPE: _RDR_DECODERS,
    LGT_DEVICE_TYPE: _LGT_DECODERS,
    SHF_DEVICE_TYPE: _SHF_DECODERS,
    LEV_DEVICE_TYPE: _LEV_DECODERS,
}


def decode(payload: bytes, device_type: int) -> dict:
    """Decode one 8-byte payload heard on a channel of `device_type`.

    `device_type` is not decoration: the combined sensor's page has no page
    number, so byte 0 cannot be trusted to name a page unless the channel says
    it is not 0x79. Heart rate needs it for a second reason: its byte 0 carries
    a toggle bit that is not part of the page number.
    """
    if len(payload) < 8:
        raise ValueError(f"payload is {len(payload)} bytes, need 8")
    payload = bytes(payload[:8])

    if device_type == BSC_COMBINED_DEVICE_TYPE:
        result = decode_bsc_combined(payload)
        result["page"] = None
        return result

    # Dispatched on device type before payload[0] is looked at, as for the
    # combined page: the page-number space belongs to the device type.
    if device_type in (BSC_SPEED_DEVICE_TYPE, BSC_CADENCE_DEVICE_TYPE):
        return decode_bsc_standalone(payload)

    # Compat pages are decoded only on a device type this project actually puts
    # them on: the same numbers mean something else elsewhere (0x70 is inside
    # 0x60's reserved range), and claiming them everywhere would be the "device
    # type is a proof, not a hint" mistake docs/profile-registry.md warns about.
    if device_type in COMPAT_DEVICE_TYPES:
        decoder = _COMPAT_DECODERS.get(payload[0] & HR_PAGE_NUMBER_MASK)
        if decoder is not None:
            return decoder(payload)

    if device_type == HRM_DEVICE_TYPE:
        return decode_hr(payload)

    # Bike Lights' shared channel carries the broadcast pages with bytes 0
    # and 1 swapped (light index first): swap back, then decode as 0x23.
    if device_type == LGT_SHARED_DEVICE_TYPE:
        phase = decode_lgt_phase(payload)
        if phase is not None:           # RadiANT phase marker, address 0
            return {"page": LGT_PAGE_PHASE, "light_index": payload[0],
                    "mode": phase["mode"], "net_count": phase["net_count"],
                    "sync_off": phase["sync_off"], "sub": phase["sub"],
                    "shared": True, "radiant_phase": True}
        bc = lgt_from_shared(payload)
        decoder = _LGT_DECODERS.get(bc[0])
        result = decoder(bc) if decoder else {"page": bc[0], "raw": payload}
        result["shared"] = True
        return result

    # FE-C and SDM are dispatched on the DEVICE TYPE before payload[0] is
    # looked at, and that ordering is load-bearing rather than tidy: module
    # docstring trap 4 covers the 0x10/0x11/0x12 collision with bicycle power,
    # and SDM's 0x10 collides with both.
    if device_type == FEC_DEVICE_TYPE:
        decoder = _FEC_DECODERS.get(payload[0])
        if decoder is not None:
            return decoder(payload)
    elif device_type == SDM_DEVICE_TYPE:
        decoder = _SDM_DECODERS.get(payload[0])
        if decoder is not None:
            return decoder(payload)
    else:
        # Profiles keyed purely on device type with no page-number trap.
        # Tracker, RD and Controls had decoders here for a while that
        # decode() never reached; the radar joined them in the same table.
        decoders = _TYPE_DECODERS.get(device_type)
        if decoders is not None:
            decoder = decoders.get(payload[0])
            if decoder is not None:
                return decoder(payload)

    decoder = _PAGE_DECODERS.get(payload[0])
    if decoder is None:
        return {"page": payload[0], "raw": payload}
    return decoder(payload)


# ---------------------------------------------------------------------------
# Capture files
# ---------------------------------------------------------------------------

CAPTURE_HEADER = ("# ant capture v1: <seconds> <device_type> <device_number> "
                  "<8 payload bytes>")

# v2 appends two columns, kind and RSSI, for recordings where the message kind
# (broadcast/acked/burst) and the direction matter - a bidirectional profile's
# command pages, or a sniffer that hears both ends. A v1 reader that takes the
# first four columns keeps working; parse_capture_line does exactly that.
CAPTURE_HEADER_V2 = ("# ant capture v2: <seconds> <device_type> <device_number> "
                     "<8 payload bytes> <kind> <rssi dBm|->")

# The kind column. The letter is the message kind, the CASE is the direction:
# upper case travelled from the channel master (the sensor) towards the
# slave, lower case towards the master - a display's acked command, or a page
# the recording tool itself transmitted.
CAPTURE_KINDS = {
    "B": "broadcast from master", "A": "acked from master",
    "S": "burst from master",
    "b": "broadcast to master", "a": "acked to master", "s": "burst to master",
}


class CaptureRecord(tuple):
    """One .antcap line with the v2 columns: (t, device_type, device_number,
    payload, kind, rssi). kind and rssi are None for a v1 line.

    A tuple subclass so the first four fields unpack where read_capture's
    4-tuples did, but it is six long - code that needs the old shape slices."""

    __slots__ = ()

    def __new__(cls, t, device_type, device_number, payload, kind=None,
                rssi=None):
        return tuple.__new__(cls, (t, device_type, device_number,
                                   bytes(payload), kind, rssi))

    t = property(lambda self: self[0])
    device_type = property(lambda self: self[1])
    device_number = property(lambda self: self[2])
    payload = property(lambda self: self[3])
    kind = property(lambda self: self[4])
    rssi = property(lambda self: self[5])


def format_capture_line(t: float, device_type: int, device_number: int,
                        payload: bytes, kind: str | None = None,
                        rssi: int | None = None) -> str:
    """One captured packet, as a line of a .antcap file.

        12.345678 0B 3A17 1006ff5039300064            (v1)
        12.345678 28 3A17 30050a1b000000ff B -61      (v2)

    Deliberately not JSON. These captures are replayed through the C decoders
    in zephyr_aerosense's host tests, and a line of this shape is one sscanf
    there against a parser dependency for JSON.

    The device number is not decoration either: two sensors can share a device
    type - a power meter emitting standard pages and one emitting torque pages
    are both 0x0B - and merging their streams produces one analysis of two
    unrelated series, the same mistake as write-back item 1 made in the
    analysis tool instead of the firmware.

    With `kind` (a CAPTURE_KINDS letter) the line is v2; `rssi` is then dBm or
    None, written "-". Without `kind` the line is v1, byte for byte as before.
    """
    line = (f"{t:.6f} {device_type:02X} {device_number & 0xFFFF:04X} "
            f"{bytes(payload[:8]).hex()}")
    if kind is None:
        if rssi is not None:
            raise ValueError("rssi needs a kind (v2 line)")
        return line
    if kind not in CAPTURE_KINDS:
        raise ValueError(f"unknown capture kind {kind!r}")
    return f"{line} {kind} {'-' if rssi is None else int(rssi)}"


def parse_capture_record(line: str):
    """A v1 or v2 line as a CaptureRecord. None for blanks and comments."""
    line = line.strip()
    if not line or line.startswith("#"):
        return None
    parts = line.split()
    if len(parts) not in (4, 6):
        raise ValueError(f"malformed capture line: {line!r}")
    kind = rssi = None
    if len(parts) == 6:
        kind = parts[4]
        if kind not in CAPTURE_KINDS:
            raise ValueError(f"unknown capture kind in line: {line!r}")
        rssi = None if parts[5] == "-" else int(parts[5])
    return CaptureRecord(float(parts[0]), int(parts[1], 16),
                         int(parts[2], 16), bytes.fromhex(parts[3]),
                         kind, rssi)


def parse_capture_line(line: str):
    """Inverse of format_capture_line, as a 4-tuple: (t, device_type,
    device_number, payload). Reads v1 and v2 lines; v2's kind and RSSI are
    dropped here - parse_capture_record keeps them."""
    record = parse_capture_record(line)
    return None if record is None else tuple(record[:4])


def write_capture(path: str, records, comments=()) -> None:
    """Write a capture, with `comments` recorded as # lines above the data.

    Records are 4-tuples (v1) or 6-tuples with kind and RSSI (v2); one 6-tuple
    with a kind makes the whole file v2 by header."""
    records = list(records)
    v2 = any(len(r) >= 6 and r[4] is not None for r in records)
    with open(path, "w") as handle:
        handle.write((CAPTURE_HEADER_V2 if v2 else CAPTURE_HEADER) + "\n")
        for comment in comments:
            handle.write(f"# {comment}\n")
        for record in records:
            t, device_type, device_number, payload = record[:4]
            kind = record[4] if len(record) >= 6 else None
            rssi = record[5] if len(record) >= 6 else None
            handle.write(format_capture_line(t, device_type, device_number,
                                             payload, kind, rssi) + "\n")


def read_capture(path: str) -> list:
    """Read a capture written by write_capture. Returns a list of 4-tuple
    records (v2 columns dropped; read_capture_records keeps them)."""
    return [tuple(r[:4]) for r in read_capture_records(path)]


def read_capture_records(path: str) -> list:
    """Read a v1 or v2 capture as CaptureRecords."""
    records = []
    with open(path) as handle:
        for line in handle:
            record = parse_capture_record(line)
            if record is not None:
                records.append(record)
    return records


# Profiles this project simulates and verifies, keyed by the --profile name the
# tools take. Kept here rather than in either tool so ant_sim.py and
# ant_verify.py cannot disagree about a period, which would show up as a loss
# figure rather than as an error.
PROFILES = {
    "power": {
        "device_type": BPWR_DEVICE_TYPE,
        "period": BPWR_PERIOD,
        "pages": (PAGE_POWER_STANDARD,),
        "label": "bicycle power, standard page 0x10",
    },
    "power-torque": {
        "device_type": BPWR_DEVICE_TYPE,
        "period": BPWR_PERIOD,
        "pages": (PAGE_POWER_WHEEL_TORQUE, PAGE_POWER_CRANK_TORQUE),
        "label": "bicycle power, torque pages 0x11 and 0x12",
    },
    "power-torque-freq": {
        "device_type": BPWR_DEVICE_TYPE,
        "period": BPWR_PERIOD,
        "pages": (PAGE_POWER_TORQUE_FREQ,),
        "label": "bicycle power, torque frequency page 0x20",
    },
    "csc": {
        "device_type": BSC_COMBINED_DEVICE_TYPE,
        "period": BSC_COMBINED_PERIOD,
        "pages": (),
        "label": "combined speed and cadence, device type 0x79",
    },
    # The other compat target. Half- and quarter-rate variants are HRM_PERIODS
    # - a period mismatch means the channel never opens at all.
    "heart-rate": {
        "device_type": HRM_DEVICE_TYPE,
        "period": HRM_PERIOD,
        "pages": (PAGE_HR_DEFAULT, PAGE_HR_CUMULATIVE_TIME,
                  PAGE_HR_MANUFACTURER, PAGE_HR_PRODUCT,
                  PAGE_HR_PREVIOUS_BEAT, PAGE_HR_CAPABILITIES,
                  PAGE_HR_BATTERY, PAGE_HR_DEVICE_INFO),
        "label": "heart rate, device type 0x78",
    },
    # The treadmill's two masters, run side by side on one radio by
    # apps/treadmill. Separate channels, separate periods - a bench run that
    # wants both needs two --profile arguments. 8192 and 8134 (~4.00 Hz and
    # ~4.03 Hz) BEAT against each other with a ~35 s period: the contention
    # case docs/treadmill-reference-design.md's bench procedure measures, and
    # the reason CONFIG_TREADMILL_ANT_BOTH can be turned off.
    "fec-treadmill": {
        "device_type": FEC_DEVICE_TYPE,
        "period": FEC_PERIOD,
        "pages": (PAGE_FEC_GENERAL, PAGE_FEC_SETTINGS, PAGE_FEC_TREADMILL),
        "label": "fitness equipment (treadmill), device type 0x11",
    },
    # A smart trainer, as a RECEIVE profile for measuring loss on a real one
    # (Zwift's FE-C channel). Same type and period as the treadmill above; only
    # the type-specific page differs.
    "fec-bike": {
        "device_type": FEC_DEVICE_TYPE,
        "period": FEC_PERIOD,
        "pages": (PAGE_FEC_GENERAL, PAGE_FEC_TRAINER),
        "label": "fitness equipment (indoor bike), device type 0x11",
    },
    "radar": {
        "device_type": RDR_DEVICE_TYPE,
        "period": RDR_PERIOD,
        "pages": (PAGE_RDR_TARGETS_A,),
        "label": "bike radar, device type 0x28",
    },
    "bike_lights": {
        "device_type": LGT_DEVICE_TYPE,
        "period": LGT_PERIOD,
        "pages": (PAGE_LGT_STATE,),
        "label": "bike light (broadcast channel), device type 0x23",
    },
    "shifting": {
        "device_type": SHF_DEVICE_TYPE,
        "period": SHF_PERIOD,
        "pages": (PAGE_SHF_STATUS, PAGE_SHF_EVENTS),
        "label": "shifting, device type 0x22",
    },
    "sdm": {
        "device_type": SDM_DEVICE_TYPE,
        "period": SDM_PERIOD,
        "pages": (PAGE_SDM_DEFAULT, PAGE_SDM_BASE, PAGE_SDM_CALORIES),
        "label": "stride-based speed and distance, device type 0x7C",
    },
    # Device type 0x60 is per-node by design - the period is announced in
    # descriptor frame 0, not fixed by the type - so docs/profile-registry.md
    # records "per-node" and the registry checker skips it. The value below is
    # just what the simulator picks, for a familiar-looking capture.
    "telemetry": {
        "device_type": RADIANT_TLM_DEVICE_TYPE,
        "period": RADIANT_TLM_PERIOD_DEFAULT,
        "pages": (PAGE_TLM_DESCRIPTOR, 0x01, 0x02),
        "label": "RadiANT generic telemetry, device type 0x60",
    },
    # The envelope with everything turned off: no fields, a heartbeat, and
    # page 82 - which the privacy rule then suppresses. Free to run, and the
    # cheapest exercise of the sparse path there is.
    "asset-tag": {
        "device_type": RADIANT_TLM_DEVICE_TYPE,
        "period": RADIANT_TLM_PERIOD_DEFAULT,
        "pages": (PAGE_TLM_DESCRIPTOR,),
        "label": "RadiANT sparse asset tag, device type 0x60",
    },
}



# ---------------------------------------------------------------------------
# Equipment Component Service (docs/radiant-actuator.md and the kinds'
# documents). The codecs and state machines are tools/ant_component.py's;
# import that module for them. This file only names the kinds' channel IDs,
# and does not import ant_component: tools/ant_race_scorer.py reaches this
# file and must stay independent of the verifier side (see
# test_ant_race_scorer.TestIndependence). A dict rather than *_DEVICE_TYPE
# and *_PERIOD names, because scripts/check_profile_registry.py cross-checks
# those names against the registry; the fan's FAN_DEVICE_TYPE and FAN_PERIOD
# above stay as they are.
# ---------------------------------------------------------------------------

# Kind name -> (kind number, device type, channel period in counts). The
# standby-grid kinds list their awake period (273); asleep they keep every
# 30th slot (8190 counts between messages).
ECOMP_KINDS = {
    "dropper": (1, 0x73, 273),
    "suspension": (2, 0x74, 273),
    "brake": (3, 0x63, 4096),
    "aero": (4, 0x64, 4096),
    "tire": (5, 0x65, 4096),
    "strength": (6, 0x66, 4096),
    "gear_changer": (7, 0x67, 273),
    "fan": (8, 0x62, 8192),
}


def ecomp_kind(name_or_device_type) -> int:
    """The kind number of a kind name or an Equipment Component device type."""
    if isinstance(name_or_device_type, str):
        return ECOMP_KINDS[name_or_device_type][0]
    for kind, device_type, _period in ECOMP_KINDS.values():
        if device_type == name_or_device_type:
            return kind
    raise KeyError("no Equipment Component kind for device type 0x%02X"
                   % name_or_device_type)
