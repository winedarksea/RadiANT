#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Reference model for a nonce-bound weight-scale statement (class 4)."""
from __future__ import annotations

from dataclasses import dataclass

import ant_provenance as pv
import ant_provenance_model as model

HZ = model.HZ
U32 = 1 << 32
SLOT_C64 = 16                         # 250 ms ANT slot at 64 C64/s
PROVENANCE_SLOT_DIVISOR = 2            # up to half the slots, per §12 derivation
WEIGHT_COMPUTING = 0xFFFE
WEIGHT_FAILED = 0xFFFF


@dataclass(frozen=True)
class WeightPolicy:
    max_reading_age: int = 30 * 64       # C64 device time units
    min_stability: int = 2 * 64
    strict_after_request: bool = False
    max_calibration_age: int = 0x7FFE
    max_empty_threshold: int = 10       # 0.01 kg
    allowed_resolution: tuple = (1, 2, 5, 10)


class WeightScaleModel:
    """A compact scale-side model. Time arguments are device C64 ticks.

    A request wakes signing for ``wake_window``; an accepted request records
    its timestamp and signs the currently held stable reading. The caller may
    additionally model radio airtime using ``statement_frames`` (20 frames).
    """
    def __init__(self, identity: model.DeviceIdentity, *,
                 calibration_method=1, calibration_age=0, resolution=1,
                 empty_threshold=5, wake_window=30 * 64,
                 max_awake_duration=120 * 64, simulated=False):
        if identity.certificate.equipment_type != pv.CLASS_WEIGHT_SCALE:
            raise ValueError("identity must be certified for weight scale")
        self.identity = identity
        self.signer = model.Signer(identity)
        self.boot_counter = identity.boot_counter
        self.calibration_method = calibration_method
        self.calibration_age = calibration_age
        self.resolution = resolution
        self.empty_threshold = empty_threshold
        self.wake_window = wake_window
        self.max_awake_duration = max_awake_duration
        self.simulated = simulated
        self.awake_started = None
        self.awake_until = None
        self.awake = False
        self.load = 0
        self.weight = WEIGHT_FAILED
        self.stable_since = None
        self.stable = False
        self.zero_time = 0
        self.zeroed_unloaded = False
        self.loaded_tare = False
        self.weighing_counter = 0
        self.unloaded_between = False
        self.ever_reading = False
        self.settings_epoch = 0
        self.last_request = None

    def set_load(self, centi_kg: int, at: int) -> None:
        if not 0 <= centi_kg <= 0xFFFF:
            raise ValueError("load outside u16")
        self.load = centi_kg
        if centi_kg <= self.empty_threshold and self.ever_reading:
            self.unloaded_between = True
        self.stable = False
        self.stable_since = None

    def step_on(self, centi_kg: int, at: int) -> None:
        self.set_load(centi_kg, at)
        self.weighing_counter = (self.weighing_counter + 1) & 0xFFFFFFFF
        self.weight = centi_kg

    def step_off(self, at: int) -> None:
        self.set_load(0, at)

    def set_stable(self, stable: bool, at: int) -> None:
        self.stable = bool(stable)
        if stable:
            self.stable_since = at
            self.weight = self.load
            self.ever_reading = True

    def zero(self, at: int) -> None:
        # As the device (radiant_profile_provenance_scale.c): offset 39 is
        # the unloaded zero's time, so a loaded tare sets the tare flag and
        # moves neither the zero time nor the power-on zero flag.
        unloaded = self.load <= self.empty_threshold
        self.loaded_tare = not unloaded
        if unloaded:
            self.zero_time = at & 0xFFFFFFFF
            self.zeroed_unloaded = True

    def calibrate(self, *, method: int, age: int = 0) -> None:
        self.calibration_method = method
        self.calibration_age = age
        self.settings_epoch = (self.settings_epoch + 1) & 0xFFFF

    def wake(self, at: int) -> None:
        """Begin the scale's awake broadcast interval."""
        self.awake = True
        self.awake_started = at
        self.awake_until = at + min(self.wake_window, self.max_awake_duration)

    def sleep(self) -> None:
        self.awake = False
        self.awake_started = None
        self.awake_until = None

    def status_for_op(self, op: int) -> int | None:
        """Status-only unsupported-op behavior for the no-session scale."""
        if op in (pv.OP_OPEN_SESSION, pv.OP_SESSION_CTL):
            return pv.STATUS_NOT_SUPPORTED
        if op in (pv.OP_GET_CERT, pv.OP_GET_STATEMENT, pv.OP_RESEND):
            return None
        return pv.STATUS_NOT_SUPPORTED

    def request_statement(self, nonce: bytes, at: int) -> bytes | None:
        """Accept GET_STATEMENT; None means asleep or no stable reading."""
        if len(nonce) != pv.NONCE_LEN:
            raise ValueError("nonce must be 16 bytes")
        if not self.awake or self.awake_until is None or at > self.awake_until:
            return None
        if not self.stable or self.stable_since is None:
            return None
        cap = self.awake_started + self.max_awake_duration
        self.awake_until = min(at + self.wake_window, cap)
        self.last_request = at & 0xFFFFFFFF
        duration = 0 if self.stable_since is None else max(0, at-self.stable_since)
        flags = (int(self.unloaded_between) | (int(self.zeroed_unloaded) << 1)
                 | (int(self.loaded_tare) << 2))
        settings = pv.WeightSettingsRecord(
            request_time=at & 0xFFFFFFFF, weighing_counter=self.weighing_counter,
            zero_time=self.zero_time, stable_duration=min(duration, 0xFFFF),
            flags=flags, cal_method=self.calibration_method,
            cal_age=self.calibration_age, resolution=self.resolution,
            empty_threshold=self.empty_threshold, epoch=self.settings_epoch)
        sentinel = self.weight in (WEIGHT_COMPUTING, WEIGHT_FAILED)
        manifest = pv.Manifest(
            cls=pv.CLASS_WEIGHT_SCALE,
            vouch=(pv.VOUCH_WEIGHT_LOADED_TARE if self.loaded_tare else 0) |
                  (pv.VOUCH_SENSOR_FAULT if sentinel else 0) |
                  (pv.VOUCH_SIMULATED if self.simulated else 0), source=11,
            upstream=0, boot_counter=self.boot_counter,
            statement_counter=self.signer.next_counter(),
            firmware=self.identity.firmware, tick=(self.stable_since or at) & 0xFFFFFFFF,
            accumulator=self.weight, sibling=self.identity.sibling,
            settings=settings)
        # Counter was allocated above, so sign directly to avoid a second increment.
        signature = pv.sign(self.identity.device_d,
            pv.tbs_plain(self.identity.cert_hash, self.identity.serving,
                         nonce, manifest))
        st = pv.PlainStatement(manifest, signature)
        self.unloaded_between = False
        return st.encode()

    @staticmethod
    def statement_frames(obj: bytes, toggle: int = 0) -> list[bytes]:
        return pv.split_object(pv.KIND_STATEMENT, toggle, pv.STATEMENT_PLAIN, obj)

    @staticmethod
    def frames_with_loss(frames: list[bytes], dropped=()) -> list[bytes]:
        """Model first pass followed by one explicit repair per lost frame."""
        dropped = set(dropped)
        if any(i < 0 or i >= len(frames) for i in dropped):
            raise ValueError("dropped frame index outside transfer")
        return list(frames) + [frames[i] for i in sorted(dropped)]

    def transfer_timing(self, *, start_at: int, frame_count: int,
                        dropped=()) -> dict:
        """Bound transfer completion under half-slot allocation.

        Device time is C64 (1/64 s). Each frame consumes two 250 ms slots;
        lost frames each consume one repair pass at the same rate.
        """
        dropped = tuple(dropped)
        total_frames = frame_count + len(dropped)
        duration = total_frames * PROVENANCE_SLOT_DIVISOR * SLOT_C64
        finish = start_at + duration
        return {"start_c64": start_at, "frames": frame_count,
                "repair_frames": len(dropped), "slots_per_frame": 2,
                "slot_c64": SLOT_C64, "duration_c64": duration,
                "finish_c64": finish,
                "within_wake_window": (self.awake and self.awake_until is not None and
                                        finish <= self.awake_until)}

    def transfer_fits(self, *, start_at: int, frame_count: int,
                      dropped=()) -> bool:
        return self.transfer_timing(start_at=start_at, frame_count=frame_count,
                                    dropped=dropped)["within_wake_window"]

