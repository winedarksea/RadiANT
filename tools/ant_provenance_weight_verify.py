#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Verifier and signed weigh-in receipt for provenance class 4."""
from __future__ import annotations

from dataclasses import dataclass

import ant_provenance as pv
import ant_provenance_trust as trust_mod
from ant_provenance_weight import (
    WEIGHT_COMPUTING,
    WEIGHT_FAILED,
    WeightPolicy,
)

U32 = 1 << 32
DEVICE_HZ = 64


@dataclass
class WeightReplayState:
    """Server-owned replay memory, shared for a certified device across entrants."""
    counters: dict

    def __init__(self): self.counters = {}

    def accept(self, fingerprint: bytes, boot: int, counter: int) -> bool:
        key = (bytes(fingerprint), boot)
        prev = self.counters.get(key, 0)
        if counter <= prev:
            return False
        self.counters[key] = counter
        return True

    def is_fresh(self, fingerprint: bytes, boot: int, counter: int) -> bool:
        return counter > self.counters.get((bytes(fingerprint), boot), 0)


@dataclass(frozen=True)
class WeighInReceipt:
    authenticated: bool
    verified: bool
    verdict: str
    reasons: tuple
    weight_centi_kg: int | None
    weight_kg: float | None
    issued_at_us: int
    stable_device_time: int | None
    request_device_time: int | None
    signed_age_c64: int | None
    weighing_counter: int | None
    settings_epoch: int | None
    calibration_age: int | None
    nonce: bytes
    cert_fingerprint: str | None
    # The certificate the reading verified under, kept so the race server
    # can recheck the scale's trust at adjudication (not in to_obj).
    cert_bytes: bytes | None = None
    # Server time the signed reading arrived; `issued_at_us` is the
    # weigh-in's own time (the race server passes its request's).
    received_at_us: int | None = None

    @property
    def calibration_clock(self) -> str | None:
        """Which clock the calibration age is on: "ticks", "boots" or None."""
        return None if self.calibration_age is None else _cal_clock(self.calibration_age)

    def to_obj(self):
        return {"authenticated": self.authenticated, "verified": self.verified,
                "verdict": self.verdict, "reasons": list(self.reasons),
                "weight_centi_kg": self.weight_centi_kg,
                "weight_kg": self.weight_kg, "issued_at_us": self.issued_at_us,
                "stable_device_time": self.stable_device_time,
                "request_device_time": self.request_device_time,
                "signed_age_c64": self.signed_age_c64,
                "weighing_counter": self.weighing_counter,
                "settings_epoch": self.settings_epoch,
                "calibration_age": self.calibration_age,
                "calibration_clock": self.calibration_clock,
                "nonce": self.nonce.hex(), "cert_fingerprint": self.cert_fingerprint}


def verify_weigh_in(cert, statement_bytes, *, trust, nonce: bytes,
                    serving: pv.ChannelId, policy: WeightPolicy | None = None,
                    now_us: int, unix_s: int | None = None,
                    replay: WeightReplayState | None = None) -> WeighInReceipt:
    policy = policy or WeightPolicy()
    nonce = bytes(nonce)
    reasons = []
    parsed_cert = None
    try:
        parsed_cert = cert if isinstance(cert, pv.Certificate) else pv.Certificate.decode(cert)
        st = pv.PlainStatement.decode(statement_bytes)
        if st.manifest.cls != pv.CLASS_WEIGHT_SCALE:
            raise pv.MalformedError("statement is not class 4")
    except (pv.MalformedError, TypeError, ValueError) as exc:
        return WeighInReceipt(False, False, "unauthenticated", (str(exc),), None, None,
                              now_us, None, None, None, None, None, None, nonce, None)
    manifest, ws = st.manifest, st.manifest.settings
    statement_check = trust_mod.check_statement(parsed_cert, serving,
        pv.STATEMENT_PLAIN, statement_bytes, nonce=nonce)
    if not statement_check.valid:
        return WeighInReceipt(False, False, "unauthenticated",
            tuple(statement_check.reasons), None, None, now_us, manifest.tick,
            ws.request_time, _signed_age(ws.request_time, manifest.tick),
            ws.weighing_counter, ws.epoch, ws.cal_age, nonce,
            pv.key_fingerprint(parsed_cert.public_key).hex())
    chain = trust.check_chain(parsed_cert,
        int(unix_s if unix_s is not None else trust.now), serving=serving)
    if not chain.accepted:
        return WeighInReceipt(False, False, "untrusted", tuple(chain.reasons),
            None, None, now_us, manifest.tick, ws.request_time,
            _signed_age(ws.request_time, manifest.tick), ws.weighing_counter,
            ws.epoch, ws.cal_age, nonce,
            pv.key_fingerprint(parsed_cert.public_key).hex())
    fingerprint = pv.key_fingerprint(parsed_cert.public_key)
    if trust.policy is not None and pv.CLASS_WEIGHT_SCALE not in trust.policy.classes:
        reasons.append("weight-scale class excluded by trust policy")
    if trust.competition:
        # The race policy's eligibility (12.2.9): minimum assurance, the
        # firmware blocklist, stale or unapplied revocation data and
        # development keys exclude a scale's W/kg as they exclude power.
        reasons.extend(trust.eligibility(chain, statement_check))
    if replay is not None and not replay.is_fresh(fingerprint, manifest.boot_counter,
                                                  ws.weighing_counter):
        reasons.append("weighing counter replay")
    # A valid negative statement is authenticated, but never verified.
    if manifest.vouch:
        reasons.append("negative statement label")
    if manifest.vouch & pv.VOUCH_SIMULATED:
        reasons.append("simulated source")
    if ws.loaded_tare:
        reasons.append("loaded tare")
    if not ws.zeroed_unloaded:
        reasons.append("scale was not zeroed unloaded this power-on")
    zero_age = (manifest.tick - ws.zero_time) & 0xFFFFFFFF
    if zero_age >= (1 << 31):
        reasons.append("zero timestamp is after the stable reading")
    age = _signed_age(ws.request_time, manifest.tick)
    if age > policy.max_reading_age:
        reasons.append("reading exceeds freshness age cap")
    if ws.stable_duration > policy.max_reading_age:
        reasons.append("reading stability duration exceeds age cap")
    if policy.strict_after_request and age >= 0:
        reasons.append("strict freshness requires reading after request")
    if ws.stable_duration < policy.min_stability:
        reasons.append("reading stability duration is below policy")
    if not ws.unloaded_between and ws.weighing_counter != 1:
        reasons.append("scale was not unloaded between readings")
    clock = _cal_clock(ws.cal_age)
    if clock is None:
        reasons.append("calibration age unavailable")
    elif clock == "boots":
        if (ws.cal_age & 0x7FFF) > policy.max_calibration_age_boots:
            reasons.append("calibration age (boots since) exceeds policy")
    elif ws.cal_age > policy.max_calibration_age_ticks:
        reasons.append("calibration age (ticks since) exceeds policy")
    if ws.resolution not in policy.allowed_resolution:
        reasons.append("resolution outside policy")
    if ws.empty_threshold > policy.max_empty_threshold:
        reasons.append("empty threshold exceeds policy")
    if ws.cal_method == 0:
        reasons.append("calibration method unavailable")
    if ws.weighing_counter == 0:
        reasons.append("weighing counter is zero")
    if manifest.accumulator in (WEIGHT_COMPUTING, WEIGHT_FAILED):
        reasons.append("scale weight is computing or failed")
    value = manifest.accumulator if manifest.accumulator not in (WEIGHT_COMPUTING, WEIGHT_FAILED) else None
    if value is not None and value <= ws.empty_threshold:
        reasons.append("weight is at or below the empty threshold")
    if replay is not None and not reasons:
        replay.accept(fingerprint, manifest.boot_counter, ws.weighing_counter)
    reasons = tuple(dict.fromkeys(reasons))
    ok = not reasons
    return WeighInReceipt(True, ok, "weigh-in verified" if ok else "authenticated but not verified",
        reasons, value, (value / 100.0 if value is not None else None), now_us,
        manifest.tick, ws.request_time, age,
        ws.weighing_counter, ws.epoch,
        ws.cal_age, nonce, fingerprint.hex(), parsed_cert.encode())


def _signed_age(request_time: int, stable_time: int) -> int:
    """Signed request-minus-reading delta in modulo-u32 C64 ticks."""
    delta = (request_time - stable_time) & 0xFFFFFFFF
    return delta if delta < (1 << 31) else delta - U32


def _cal_clock(cal_age: int) -> str | None:
    """12.1.5: 0xFFFF unavailable; bit 15 set, boots; clear, ticks."""
    if cal_age == pv.CAL_AGE_UNAVAILABLE:
        return None
    return "boots" if cal_age & 0x8000 else "ticks"
