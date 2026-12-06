#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Device model for provenance: certificate, statements, energy, latch and the
ANT transport (docs/radiant-provenance-spec.md section 12; package 4a-model).

    python -m unittest tools.test_ant_provenance_model   (from the repo root)
    python tools/gen_provenance_vectors.py [--check]    vector set 1

The reference DEVICE side of section 12, written from the spec, against which
the C device core (package 5) runs the frozen vectors of set 1:

  * 12.1.8   the one clock (C64, tick, device time), the energy rule and E(X)
             (EnergyModel), the latch with its four instants (Latch), the
             state epoch with its five bump rules and calibration age
             (MeasurementState);
  * 12.1.3,
    12.1.6   the certificate a device holds and the three statement subtypes
             it signs: plain, session-opening and close (Signer); the label
             table is the codec's (ant_provenance.LABELS);
  * 12.3.2 to
    12.3.10  every transport rule (Transport): reassembly, the ignore list,
             BUSY, IDLE / SENDING / HOLDING, the shared transfer toggle,
             RESEND with the H bit, per-slot close and opening-statement
             buffers with their holds, suspension behind a close, the
             request-frame bucket, the signature and open windows, the
             RESEND cap, the status limit, the keepalive and duplicate-reply
             limiters, and the ranking inside provenance (12.3.8). The close
             is an OPAQUE object here: the session layer signs it and hands
             it over;
  * 12.3.11  the FE-C five-message group with F1 to F5 (FecSchedule), for
             race acceptance case 23; and 12.3.12's C1 to C5 on Bicycle
             Power (PowerSchedule), for the same case repeated on 0x0B.

WHAT IS NOT HERE, ON PURPOSE: the session layer (OPEN_SESSION admission,
SESSION_CTL counters and MACs, checkpoints, notices, the close, T change,
the epoch's notices, the latch's session-open input). That is package
4b-device, which builds on this module through the extension points below
WITHOUT EDITING IT (this file is frozen with vector set 1):

  * `SessionHooks`, subclassed by the session layer. The transport calls it
    to admit an open (`admit`, a query: 12.1.10 admission), to hand over an
    opened session (`session_opened`), to ask a slot's state (`slot_state`:
    free, opening, open, closing, held; SESSION_CTL reaches the session
    layer only for open and held slots, 12.1.10 rule 6, and the keepalive
    limit applies to open ones), to deliver a SESSION_CTL frame
    (`session_ctl`), at the end of an opening statement's first pass
    (`first_pass_done`, where the start notice is queued), when a held
    close expires (`close_expired`); the latch calls `sessions_open`
    (rule 2) and `on_latch` (checkpoints) and the state calls
    `on_state_change` (vouch since open, the dev_norm range).
  * The transport's API for what the session layer produces:
    `queue_checkpoint(slot, page)` (refused unless the slot is open),
    `queue_notice` (start, state, T change, terminal, echo, final),
    `queue_duplicate_reply`, `close_accepted(slot)` (a close accepted: the
    session ends, the device is SENDING until the signed close arrives),
    `submit_close` (the signed close, opaque), `release_slot` (rule 7) and
    `end_open` (any other session end), its limiter
    `duplicate_reply_allowed`, and `slot_busy(slot)` (a close being signed
    or held, a terminal notice still being sent).
  * The device's primitives for a close: `Device.latch_crossed`,
    `Device.energy_at`, `Device.device_time`, `Device.state_manifest` and
    `Signer.sign_close`.

PROVISIONAL VALUES (ADR 0026, section 12.5) are `ModelParams` fields, never
constants: the hold time, every rate limit and the device's repeat counts.
A vector states the ModelParams it was generated with.

Where section 12 leaves a choice, this model takes the reading that fails
closed (a cheat can be denied verification, never given it) and marks it
"(P<n>)". Every marker is ratified as one of rulings R45 to R60 and written
into section 12; tools/vectors/provenance/set1/README.md maps each marker
to its ruling and section.

Time is an integer count of the device's 32,768 Hz hardware clock since
boot (`at`, `end`, `dt`). Standard library only, plus the sibling modules.
Development-only: not constant time.
"""

from __future__ import annotations

import bisect
import os
import sys
from dataclasses import dataclass, field, replace

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402

# ── 12.1.8 The one clock ────────────────────────────────────────────────────

HZ = 32768                       # the hardware count that times updates
C64_DIV = HZ // 64               # one C64 step, in counts (512)
TICK = 128 * C64_DIV             # one tick, 2 s, in counts (65536)
SECOND = HZ
U32 = 1 << 32


def c64(at: int) -> int:
    """C64 at count `at` (64 Hz since boot, unbounded here)."""
    return at // C64_DIV


def device_time(at: int) -> int:
    """device_time = C64 mod 2^32 (1/64 s units)."""
    return c64(at) % U32


def tick_of(at: int) -> int:
    """tick = (C64 >> 7) mod 2^32 (2 s units)."""
    return (c64(at) >> 7) % U32


def boundary(n: int) -> int:
    """B(n): the count at which C64 reaches 128 x n."""
    return n * TICK


def seconds(s) -> int:
    """A duration in counts."""
    return int(round(s * HZ))


# ── Provisional parameters (12.5) ───────────────────────────────────────────


@dataclass(frozen=True)
class ModelParams:
    """Every provisional device value the model depends on (12.3.6, 12.3.7,
    12.3.10, 12.5). None is a wire field. A vector carries the instance it
    was generated with, so phase C moving a default changes no vector."""

    hold: int = 30 * SECOND             # 12.3.6, after the last emitted frame
    hold_cap: int = 300 * SECOND        # 12.3.6 hard cap from the first frame
    close_hold: int = 300 * SECOND      # 12.3.6, from completion of signing
    partial_timeout: int = 10 * SECOND  # 12.3.4 (not provisional)
    ignore_window: int = 10 * SECOND    # 12.3.4 (not provisional)
    bucket_burst: int = 16              # request frames processed
    bucket_refill_per_s: int = 8
    sign_window: int = 10 * SECOND      # plain and opening statements
    open_window: int = 30 * SECOND
    resend_cap: int = 4                 # per object; a held close is exempt
    keepalives_per_s: int = 4           # per slot (R22)
    dup_reply_interval: int = 4 * SECOND  # per slot
    status_interval: int = 2 * SECOND
    # The device's repeat choices inside 12.3.7's ranges (P6).
    notice_repeats: int = 4             # 3 or 4
    echo_repeats: int = 3               # 2 or 3
    final_repeats: int = 3              # 1 to 3

    def __post_init__(self):
        if not 3 <= self.notice_repeats <= 4:
            raise ValueError("12.3.7: a notice is sent 3 or 4 times")
        if not 2 <= self.echo_repeats <= 3:
            raise ValueError("12.3.7: a time echo is sent 2 or 3 times")
        if not 1 <= self.final_repeats <= 3:
            raise ValueError("12.3.7: a final page is sent 1 to 3 times")
        if self.bucket_burst < 1 or self.bucket_refill_per_s < 1:
            raise ValueError("the request-frame bucket needs a burst and a "
                             "refill")

    def to_obj(self) -> dict:
        return {k: getattr(self, k) for k in self.__dataclass_fields__}


# ── 12.1.8 Energy and E(X) ──────────────────────────────────────────────────


@dataclass(frozen=True)
class Update:
    """One measurement update: `value` (W, or cm/s for the time and distance
    class) over the covered interval [end - dt, end] of the hardware clock,
    processed at `at` (at >= end: a delayed work queue processes late, but
    dt is measured on the hardware clock)."""

    at: int
    end: int
    dt: int
    value: int

    @property
    def start(self) -> int:
        return self.end - self.dt


class EnergyModel:
    """The device's one energy accumulator (12.1.8). Each processed update
    credits value x dt in value x (1/32768 s) units, in unbounded precision
    (the spec's "at least 64 bits"); E(X) is converted to whole joules (or
    centimetres) modulo 2^32 only when asked. Covered intervals may leave
    gaps (an event-driven meter coasting credits nothing) but never
    overlap."""

    def __init__(self):
        self._starts = []
        self._ends = []
        self._values = []
        self._prefix = [0]
        self.updates = []

    def credit(self, update: Update) -> None:
        if update.dt < 0 or update.value < 0:
            raise ValueError("an update covers dt >= 0 at a value >= 0")
        if self._ends and update.start < self._ends[-1]:
            raise ValueError("measurement updates' covered intervals never "
                             "overlap (start %d < previous end %d)"
                             % (update.start, self._ends[-1]))
        self._starts.append(update.start)
        self._ends.append(update.end)
        self._values.append(update.value)
        self._prefix.append(self._prefix[-1] + update.value * update.dt)
        self.updates.append(update)

    def raw_at(self, x: int) -> int:
        """Sum over processed updates of value x (the part of the covered
        interval at or before x), in value x (1/32768 s)."""
        i = bisect.bisect_right(self._ends, x)
        total = self._prefix[i]
        if i < len(self._ends) and self._starts[i] < x:
            total += self._values[i] * (x - self._starts[i])
        return total

    def at(self, x: int) -> int:
        """E(X): whole joules (or centimetres) modulo 2^32."""
        return (self.raw_at(x) // HZ) % U32

    @property
    def raw_total(self) -> int:
        return self._prefix[-1]

    def covered(self, x: int) -> bool:
        """Some processed update's covered interval ends at or after x."""
        return bool(self._ends) and self._ends[-1] >= x


# ── 12.1.4, 12.1.5, 12.1.8 Measurement state and the epoch ──────────────────

DEV_NORM_LIMIT = 64
SETTINGS_FIELDS = ("reported_kind", "left_gain", "right_gain", "crank_length",
                   "field_status", "auto_zero_supported", "auto_zero_on",
                   "dev_norm_threshold")


@dataclass
class Calibration:
    """The last calibration result: `tick` when taken in this boot, else
    `boots_ago` (boot counter now minus the stored value); `persisted`
    False for one kept in RAM only (unavailable after a reboot)."""

    tick: int | None = None
    boots_ago: int | None = None
    persisted: bool = True


class MeasurementState:
    """Everything a manifest latches besides the tick and the energy: the
    settings record's fields, vouch, source, dev_norm, calibration and the
    state epoch (12.1.5, 12.1.8). Mutated only by the Device, which latches
    every crossed boundary before applying a change (rule 4)."""

    def __init__(self, *, cls=pv.CLASS_TRAINER, source=1, upstream=0,
                 vouch=0, reported_kind=0, left_gain=pv.GAIN_UNITY,
                 right_gain=pv.GAIN_UNAVAILABLE,
                 crank_length=pv.CRANK_UNAVAILABLE,
                 field_status=(0, 2, 2, 0), auto_zero_supported=0,
                 auto_zero_on=0, cal_method=0, cal_over_air=0,
                 calibration: Calibration | None = None,
                 dev_norm=pv.DEV_NORM_UNAVAILABLE, dev_norm_threshold=0):
        self.cls = cls
        self.source = source
        self.upstream = upstream
        self.vouch = vouch
        self.reported_kind = reported_kind
        self.left_gain = left_gain
        self.right_gain = right_gain
        self.crank_length = crank_length
        self.field_status = tuple(field_status)
        self.auto_zero_supported = auto_zero_supported
        self.auto_zero_on = auto_zero_on
        self.cal_method = cal_method
        self.cal_over_air = cal_over_air
        self.calibration = calibration
        self.dev_norm = dev_norm
        self.dev_norm_threshold = dev_norm_threshold
        # The epoch starts at 0 at boot with first affected tick 0 and the
        # boot-time dev_norm as its reference.
        self.epoch = 0
        self.first_affected_tick = 0
        self.epoch_ref = dev_norm
        self._bump_interval = None       # the k of (B(k), B(k+1)) bumped
        self._vouch_bit2()
        self.record(0)                   # validate the boot state

    # 12.1.4 vouch bit 2 follows dev_norm against the manufacturer's limit.
    def _vouch_bit2(self) -> None:
        if self.dev_norm == pv.DEV_NORM_UNAVAILABLE:
            return                       # unknown: left as it was (P9)
        if abs(self.dev_norm) > DEV_NORM_LIMIT:
            self.vouch |= 0x04
        else:
            self.vouch &= ~0x04

    def bump(self, at: int, *, c64_per_tick: int = 128) -> None:
        """One epoch bump per tick boundary (12.1.8): every change applied
        between B(k) and B(k + 1) is the same bump, first affected tick
        k + 1. The reference dev_norm becomes the value at the last change
        the bump absorbs (P8)."""
        k = c64(at) // c64_per_tick
        if self._bump_interval != k:
            self.epoch = (self.epoch + 1) % (1 << 16)
            self.first_affected_tick = (k + 1) % U32
            self._bump_interval = k
        self.epoch_ref = self.dev_norm

    def calibration_age(self, tick: int) -> int:
        cal = self.calibration
        if cal is None:
            return pv.CAL_AGE_UNAVAILABLE
        if cal.tick is not None:
            return min(max(tick - cal.tick, 0), pv.CAL_AGE_SATURATED)
        if cal.boots_ago is None or not cal.persisted:
            return pv.CAL_AGE_UNAVAILABLE
        return 0x8000 | min(cal.boots_ago, pv.CAL_AGE_SATURATED)

    def record(self, tick: int) -> pv.SettingsRecord:
        """The 19-byte settings record as of `tick` (12.1.5)."""
        return pv.SettingsRecord(
            reported_kind=self.reported_kind, left_gain=self.left_gain,
            right_gain=self.right_gain, crank_length=self.crank_length,
            field_status=self.field_status,
            auto_zero_supported=self.auto_zero_supported,
            auto_zero_on=self.auto_zero_on, cal_method=self.cal_method,
            cal_over_air=self.cal_over_air,
            cal_age=self.calibration_age(tick), dev_norm=self.dev_norm,
            dev_norm_threshold=self.dev_norm_threshold,
            epoch_ref_dev_norm=self.epoch_ref, epoch=self.epoch,
            first_affected_tick=self.first_affected_tick, cls=self.cls)

    def would_bump_dev_norm(self, value: int) -> bool:
        """Rules 4 and 5 (and vouch bit 2, rule 1) for a new dev_norm."""
        old, unavail = self.dev_norm, pv.DEV_NORM_UNAVAILABLE
        if (old == unavail) != (value == unavail):
            return True                                   # rule 4
        if value == unavail:
            return False
        bit2 = 0x04 if abs(value) > DEV_NORM_LIMIT else 0
        if bit2 != (self.vouch & 0x04):
            return True                                   # rule 1 via bit 2
        ref = self.epoch_ref
        if ref == unavail:
            return False
        return abs(value - ref) > self.dev_norm_threshold  # rule 5, 16 bits


# ── Latched ticks ───────────────────────────────────────────────────────────


@dataclass(frozen=True)
class Latched:
    """One latched boundary: tick n, E(B(n)) and the manifest state, taken
    in one step (12.1.8 "What is captured"). `rule` says which instant took
    it: 'update' (1), 'transmit' (2), 'sign' (3), 'settings' (4), 'close'
    or 'boot'; `at` is the count at which it was taken."""

    tick: int
    energy: int
    at: int
    rule: str
    cls: int
    vouch: int
    source: int
    upstream: int
    settings: pv.SettingsRecord

    @property
    def epoch(self) -> int:
        return self.settings.epoch


# ── 12.1.3, 12.1.6 The signer ───────────────────────────────────────────────


@dataclass
class DeviceIdentity:
    """What a device holds and never changes inside a boot: its key and
    certificate (the boot check of 12.1.8 has passed: same key), serving and
    sibling channel IDs, firmware id and provenance boot counter."""

    device_d: int
    certificate: pv.Certificate
    serving: pv.ChannelId
    sibling: pv.ChannelId
    firmware: pv.FirmwareId
    boot_counter: int

    def __post_init__(self):
        if pv.compressed_of(self.device_d) != self.certificate.public_key:
            raise ValueError("12.1.8 boot check: the certificate's public key "
                             "is not the stored device key; provenance is "
                             "disabled")
        if not pv.Certificate.decode(self.certificate.encode()) == \
                self.certificate:
            raise ValueError("certificate does not round-trip")

    @property
    def cert_bytes(self) -> bytes:
        return self.certificate.encode()

    @property
    def cert_hash(self) -> bytes:
        return pv.cert_hash(self.cert_bytes)


class Signer:
    """The device's signatures (12.1.6): plain, session-opening and close
    statements. The statement counter restarts at 1 every boot and a failed
    signature consumes its value (R9, R41)."""

    def __init__(self, identity: DeviceIdentity):
        self.identity = identity
        self.counter = 0
        self.fail_next = 0               # test hook: failed signatures

    def next_counter(self) -> int:
        self.counter = (self.counter + 1) % U32
        return self.counter

    def manifest(self, latched: Latched, counter: int,
                 accumulator: int | None = None) -> pv.Manifest:
        i = self.identity
        return pv.Manifest(
            cls=latched.cls, vouch=latched.vouch, source=latched.source,
            upstream=latched.upstream, boot_counter=i.boot_counter,
            statement_counter=counter, firmware=i.firmware,
            tick=latched.tick,
            accumulator=latched.energy if accumulator is None else accumulator,
            sibling=i.sibling, settings=latched.settings)

    def _counter_for_signature(self) -> int:
        """A counter value for one signature. A failed signature consumes
        it, so the next attempt carries the next value."""
        while self.fail_next:
            self.fail_next -= 1
            self.next_counter()
        return self.next_counter()

    def sign_plain(self, latched: Latched, nonce: bytes) -> pv.PlainStatement:
        m = self.manifest(latched, self._counter_for_signature())
        i = self.identity
        sig = pv.sign(i.device_d, pv.tbs_plain(i.cert_hash, i.serving, nonce,
                                               m))
        return pv.PlainStatement(m, sig)

    def sign_open(self, latched: Latched, verifier_pub_xy: bytes,
                  context_hash: bytes, eph_d: int, slot: int,
                  t_code: int) -> tuple:
        """(OpeningStatement, open_hash, SessionKeys). The verifier key was
        validated before the manifest was taken (12.3.10)."""
        m = self.manifest(latched, self._counter_for_signature())
        i = self.identity
        eph_pub = pv.compressed_of(eph_d)
        tbs = pv.tbs_open(i.cert_hash, i.serving, verifier_pub_xy,
                          context_hash, m, eph_pub, slot, t_code)
        st = pv.OpeningStatement(m, eph_pub, slot, t_code,
                                 pv.sign(i.device_d, tbs))
        open_hash = pv.statement_hash(tbs)
        keys = pv.derive_session_keys(pv.ecdh_device(eph_d, verifier_pub_xy),
                                      open_hash)
        return st, open_hash, keys

    def sign_close(self, manifest_state: Latched, accumulator: int,
                   open_hash: bytes, tail: pv.CloseTail) -> pv.CloseStatement:
        """The signed close (12.1.11) for the session layer: the manifest is
        the state at acceptance (`manifest_state`, from
        Device.state_manifest) with the accumulator latched then."""
        m = self.manifest(manifest_state, self._counter_for_signature(),
                          accumulator)
        i = self.identity
        sig = pv.sign(i.device_d, pv.tbs_close(i.cert_hash, i.serving,
                                               open_hash, m, tail))
        return pv.CloseStatement(m, tail, sig)


# ── The session layer's seam ────────────────────────────────────────────────


class SessionHooks:
    """The session layer (package 4b-device) subclasses this. The defaults
    are a device with NO session layer: every open is refused SLOTS_FULL
    (12.1.10: no slot free), every SESSION_CTL frame names a slot with no
    open session and is dropped before any MAC (rule 6), and the latch's
    rule 2 never runs."""

    def admit(self, device: "Device", req: pv.OpenSession, at: int):
        """(slot, granted T code), or None for SLOTS_FULL (12.1.10
        admission). A QUERY: it must not change state, because the open can
        still be refused by a window after it (P4). Called after the
        malformed and BUSY checks."""
        return None

    def ephemeral_key(self, device: "Device", slot: int, at: int) -> int:
        """The fresh device-ephemeral private key for an open."""
        return pv.p256.generate_private_key()

    def session_opened(self, device, slot, statement, open_hash, keys,
                       req, at) -> None:
        """The opening statement is signed and is in the slot's buffer:
        the session exists from here (its slot is OPENING until the first
        pass ends)."""

    def slot_state(self, device, slot: int) -> str:
        """'free', 'opening', 'open', 'closing' or 'held' (close held). The
        transport delivers SESSION_CTL only for 'open' and 'held' (12.1.10
        rule 6) and applies the keepalive limit to 'open' (R22)."""
        return "free"

    def is_duplicate(self, device, ctl: pv.SessionCtl, at: int) -> bool:
        """12.1.10 rule 3, keyless: the frame's carried content, tag
        included, equals the last accepted frame's for that slot. Asked for
        keepalives of an open slot before the keepalive limit (R59)."""
        return False

    def session_ctl(self, device, frame: pv.RequestFrame,
                    ctl: pv.SessionCtl, at: int) -> None:
        """A SESSION_CTL frame for an open slot or one whose close is held:
        never BUSY, exempt from the request-frame bucket and the ignore
        list (P3, R49); spare sub-op 3 and an over-limit keepalive already
        dropped. The counter, the duplicate rule, the release, F_dev and
        every reply are the session layer's. For a HELD slot (12.1.10 rules
        6 and 7) only an exact duplicate of the close that ended the session
        and the release are evaluated: the session layer drops a keepalive
        or a set T for a held slot before any MAC, with no reply and no
        charge to F_dev."""

    def first_pass_done(self, device, slot: int, at: int) -> None:
        """The slot's opening statement finished its first pass: queue the
        start notice (12.3.6)."""

    def close_expired(self, device, slot: int, at: int) -> None:
        """The slot's held close reached its 5 min hold."""

    def sessions_open(self, device) -> bool:
        """At least one session is open (latch rule 2)."""
        return False

    def deadlines(self, device) -> list:
        """Counts at which the session layer needs `on_timer` (the 300 s
        idle timeout, the 8 h lifetime, notice repeats). Device.advance
        calls `on_timer(device, t)` at each one in time order, after which
        that deadline must have moved past t."""
        return []

    def on_timer(self, device, at: int) -> None:
        """A deadline from `deadlines` is due at `at`."""

    def on_latch(self, device, latched: Latched) -> None:
        """A boundary was latched (the session layer computes checkpoints
        from it)."""

    def on_state_change(self, device, at: int) -> None:
        """Vouch, settings or dev_norm changed (vouch since open, the
        dev_norm range of the close)."""


# ── 12.3 The transport ──────────────────────────────────────────────────────

SHARED = "shared"
OPEN = "open"
CLOSE = "close"

# 12.3.8 ranks inside the provenance share, highest first.
RANK_ECHO_FINAL = 0      # first-time time echoes and final pages
RANK_NOTICE = 1          # other first-time notices
RANK_CLOSE = 2           # a close's object frames
RANK_STATUS = 3          # status frames (R17)
RANK_OPEN = 4            # held opening statements' frames
RANK_SHARED = 5          # the shared object's frames
RANK_DUPLICATE = 6       # re-sent replies to duplicate control frames

NOTICE_KINDS = ("state", "t_change", "start", "terminal", "echo", "final")


@dataclass
class ObjectXfer:
    """One object being sent or held: its frames, the first-pass frames
    still unsent, the frames RESENDs named (`repair`), and its timers. R45:
    while the first pass has unsent frames they go first, in index order;
    the repair frames follow, in index order."""

    where: str                   # SHARED, OPEN or CLOSE
    slot: int                    # OPEN / CLOSE; 0 for SHARED
    kind: int
    toggle: int
    subtype: int
    frames: list
    repair: set = field(default_factory=set)     # RESEND-named, sent once
    unsent: set = field(default_factory=set)     # first-pass frames left
    created: int = 0
    first_emit: int | None = None
    last_emit: int | None = None
    starter: tuple | None = None         # (op byte, payload) of a GET_CERT
    resends: int = 0
    last_resend: tuple | None = None     # (transfer id, payload)
    seq: int = 0                         # queue order inside a rank

    def __post_init__(self):
        self.repair = set()
        self.unsent = set(range(len(self.frames)))

    @property
    def first_pass(self) -> bool:
        return bool(self.unsent)

    @property
    def pending(self) -> set:
        return self.unsent | self.repair

    def next_frame(self) -> int:
        """R45: the first pass never waits for a repair frame."""
        return min(self.unsent) if self.unsent else min(self.repair)


@dataclass
class QueuedPage:
    """A notice or a duplicate reply waiting for provenance slots."""

    rank: int
    page: bytes
    copies: int
    slot: int | None = None
    kind: str = ""
    seq: int = 0
    sent: int = 0


@dataclass
class PreparedSign:
    """An accepted GET_STATEMENT or OPEN_SESSION waiting on latch rule 3."""

    op: int
    deadline: int | None
    nonce: bytes | None = None
    req: pv.OpenSession | None = None
    slot: int = 0
    t_code: int = 0
    eph_d: int = 0


class Transport:
    """Section 12.3's device side, carriage rules only. `device` supplies
    the signer, latch and hooks; `params` the provisional values."""

    def __init__(self, device: "Device", params: ModelParams):
        self.device = device
        self.p = params
        self.toggle = 0                  # R13, R39: 0 after boot
        self.shared: ObjectXfer | None = None
        self.preparing: PreparedSign | None = None
        self.opens = {0: None, 1: None}
        self.closes = {0: None, 1: None}
        self.closing = set()             # closes accepted, being signed
        self.queue = []                  # QueuedPage
        self.status_page = None          # (seq, page): one status buffer
        self.checkpoints = {0: None, 1: None}   # (seq, page)
        self.gated = {0: False, 1: False}       # P15 start-notice gate
        self.reassembly = None           # (op, tid, first_at, {index: payload})
        self.ignore = {}                 # (op, tid) -> expiry count
        self.tokens = params.bucket_burst * HZ   # scaled by HZ
        self.tokens_at = 0
        self.last_sign = None
        self.last_open = None
        self.last_status = None
        self.ka_tokens = {0: None, 1: None}     # keepalive buckets (R22)
        self.ka_at = {0: 0, 1: 0}
        self.keepalive_dropped = {0: 0, 1: 0}
        self.last_dup_reply = {0: None, 1: None}
        self.ckpt_run = 0                # 12.3.8 one-in-three counter
        self.last_close_repair = None    # R46 alternation
        self._seq = 0
        self._claim = None
        self.log = []                    # (at, event, detail)

    # ── bookkeeping ────────────────────────────────────────────────────────

    def _next_seq(self) -> int:
        self._seq += 1
        return self._seq

    def _note(self, at, what, detail=None):
        self.log.append((at, what, detail))

    def new_toggle(self) -> int:
        """The toggle a new object carries: every accepted request that
        starts a transfer is a new object, a re-requested certificate
        included; RESEND passes and duplicate replies are not (P7)."""
        value = self.toggle
        self.toggle ^= 1
        return value

    # ── timers (12.3.4, 12.3.6) ────────────────────────────────────────────

    def deadlines(self) -> list:
        out = []
        if self.reassembly is not None:
            out.append(self.reassembly[2] + self.p.partial_timeout)
        for x in [self.shared] + list(self.opens.values()):
            end = self._hold_end(x)
            if end is not None:
                out.append(end)
        for x in self.closes.values():
            if x is not None and not x.first_pass:
                out.append(x.created + self.p.close_hold)
        if self.preparing is not None and self.preparing.deadline is not None:
            out.append(self.preparing.deadline)
        return out

    def _hold_end(self, x: ObjectXfer | None):
        """When a shared object or a held opening statement stops being
        held (12.3.6): 30 s after its last EMITTED frame (each RESEND
        emission restarts it; a RESEND accepted but not yet emitted does
        not, P16), capped at 5 min from its first frame. None during its
        first pass."""
        if x is None or x.first_pass or x.first_emit is None:
            return None
        return min(x.last_emit + self.p.hold, x.first_emit + self.p.hold_cap)

    def expire(self, at: int) -> None:
        r = self.reassembly
        if r is not None and at >= r[2] + self.p.partial_timeout:
            self._note(at, "partial request dropped", (r[0], r[1]))
            self.reassembly = None
        self.ignore = {k: v for k, v in self.ignore.items() if v > at}
        end = self._hold_end(self.shared)
        if end is not None and at >= end:
            self._note(at, "hold ended", SHARED)
            self.shared = None
        for slot in (0, 1):
            end = self._hold_end(self.opens[slot])
            if end is not None and at >= end:
                self._note(at, "hold ended", (OPEN, slot))
                self.opens[slot] = None
            c = self.closes[slot]
            if c is not None and not c.first_pass and \
                    at >= c.created + self.p.close_hold:
                self._note(at, "close hold ended", slot)
                self.closes[slot] = None
                self.device.hooks.close_expired(self.device, slot, at)

    # ── state ──────────────────────────────────────────────────────────────

    def busy(self) -> bool:
        """SENDING (12.3.6, P2): an object's first pass is running (the
        shared object, an opening statement or a close; an object suspended
        behind a close still has first-pass frames), or one is being signed
        (a statement in its rule 3 wait, an accepted close). New requests
        then get BUSY; RESEND passes do not count."""
        if self.preparing is not None or self.closing:
            return True
        objs = [self.shared] + list(self.opens.values()) + \
            list(self.closes.values())
        return any(x is not None and x.first_pass for x in objs)

    def state(self) -> str:
        """IDLE, SENDING or HOLDING for the shared transfer (12.3.6)."""
        if self.busy():
            return "SENDING"
        if self.shared is not None:
            return "HOLDING"
        return "IDLE"

    def slot_busy(self, slot: int) -> bool:
        """A slot cannot open while its close is being signed or held, or
        its terminal notice is still being sent (12.1.10)."""
        if self.closes[slot] is not None or slot in self.closing:
            return True
        return any(q.slot == slot and q.kind == "terminal"
                   for q in self.queue)

    # ── status frames (12.3.5, 12.3.10) ────────────────────────────────────

    def _status(self, at, status, op_byte, detail=0) -> bool:
        """Decide a status frame: none if one was decided in the last 2 s
        (the request is then ignored, unanswered; P13). One status buffer:
        a new status replaces one not yet sent. Every "at most one per T"
        limit here (statuses, duplicate replies, the windows) allows the
        next event at exactly T (P18)."""
        if self.last_status is not None and \
                at < self.last_status + self.p.status_interval:
            self._note(at, "status suppressed", (status, op_byte, detail))
            return False
        self.last_status = at
        self.status_page = (self._next_seq(),
                            pv.StatusFrame(status, op_byte, detail).encode())
        self._note(at, "status", (status, op_byte, detail))
        return True

    # ── the request-frame bucket (12.3.10) ─────────────────────────────────

    def _bucket(self, at: int) -> bool:
        cap = self.p.bucket_burst * HZ
        self.tokens = min(cap, self.tokens + (at - self.tokens_at)
                          * self.p.bucket_refill_per_s)
        self.tokens_at = at
        if self.tokens < HZ:
            return False
        self.tokens -= HZ
        return True

    # ── inbound frames ─────────────────────────────────────────────────────

    def receive(self, frame: bytes, at: int) -> None:
        """One inbound acknowledged page 0xF6 frame (12.3.2 to 12.3.4)."""
        frame = bytes(frame)
        if len(frame) != pv.FRAME_LEN or frame[0] != pv.PAGE_TRANSFER:
            return                                  # not ours
        op = frame[2] >> 4
        if op != pv.OP_SESSION_CTL and not self._bucket(at):
            self._note(at, "bucket", frame.hex())
            return
        try:
            rf = pv.decode_request_frame(frame)
        except pv.UnknownOpError:
            self._status(at, pv.STATUS_NOT_SUPPORTED, frame[2],
                         pv.DETAIL_UNKNOWN_OP)
            return
        except pv.MalformedError:
            self._status(at, pv.STATUS_NOT_SUPPORTED, frame[2],
                         pv.DETAIL_MALFORMED)
            return
        if op == pv.OP_SESSION_CTL:
            self._session_ctl(rf, at)
        elif op == pv.OP_GET_CERT:
            self._get_cert(rf, frame[2], at)
        elif op == pv.OP_RESEND:
            self._resend(rf, frame[2], at)
        else:
            self._reassemble(rf, frame[2], at)

    def _reassemble(self, rf: pv.RequestFrame, op_byte: int, at: int) -> None:
        """Multi-frame requests (GET_STATEMENT, OPEN_SESSION), 12.3.4. The
        10 s ignore list after completion is theirs; one-frame requests have
        their own repeat rules (12.3.3, 12.3.4) and no ignore list (P10)."""
        if self.ignore.get((rf.op, rf.transfer_id), -1) > at:
            self._note(at, "ignored", (rf.op, rf.transfer_id))
            return
        r = self.reassembly
        if r is not None and (r[0], r[1]) != (rf.op, rf.transfer_id):
            self._status(at, pv.STATUS_BUSY, op_byte)     # R40: at the frame
            return
        if r is None:
            if rf.index != 0:
                self._note(at, "no reassembly open", (rf.op, rf.transfer_id,
                                                      rf.index))
                return                              # only index 0 opens it
            self.reassembly = r = (rf.op, rf.transfer_id, at, {})
        parts = r[3]
        if rf.index not in parts:
            parts[rf.index] = rf.payload            # duplicates: first stands
        if len(parts) < rf.count:
            return
        self.reassembly = None
        self.ignore[(rf.op, rf.transfer_id)] = at + self.p.ignore_window
        payload = b"".join(parts[i] for i in range(rf.count))
        try:
            req = pv.decode_request(rf.op, payload)
        except pv.MalformedError:
            self._status(at, pv.STATUS_NOT_SUPPORTED, op_byte,
                         pv.DETAIL_MALFORMED)
            return
        if rf.op == pv.OP_GET_STATEMENT:
            self._get_statement(req, op_byte, at)
        else:
            self._open_session(req, op_byte, at)

    # ── SESSION_CTL (12.3.3, 12.1.10 carriage side) ────────────────────────

    def _session_ctl(self, rf: pv.RequestFrame, at: int) -> None:
        """Never BUSY, exempt from the bucket, and in no ignore list (P3):
        its repeats are the counter's and the duplicate rule's. The spare
        sub-op and a frame naming a slot with no open session (or held
        close) are dropped before any MAC (12.1.10, rule 6). Then a
        keepalive for an open slot that is not an exact duplicate of the
        last accepted one (a keyless check, `SessionHooks.is_duplicate`) is
        charged to the slot's keepalive bucket, the excess dropped before
        any CMAC (R59, P17)."""
        ctl = pv.SessionCtl.decode(rf.payload, allow_spare=True)
        hooks = self.device.hooks
        st = hooks.slot_state(self.device, ctl.slot)
        if ctl.sub_op == pv.SUBOP_SPARE or st not in ("open", "held"):
            self._note(at, "control dropped", rf.payload.hex())
            return
        if st == "open" and ctl.sub_op == pv.SUBOP_KEEPALIVE and \
                not hooks.is_duplicate(self.device, ctl, at) and \
                not self.keepalive_allowed(ctl.slot, at):
            return
        hooks.session_ctl(self.device, rf, ctl, at)

    def keepalive_allowed(self, slot: int, at: int) -> bool:
        """R22, R59: keepalives per slot through a token bucket of
        `keepalives_per_s` per second, burst one second's worth, before any
        CMAC work. The excess is dropped and counted, never a reason to end
        the session."""
        cap = self.p.keepalives_per_s * HZ
        if self.ka_tokens[slot] is None:
            self.ka_tokens[slot] = cap
        else:
            self.ka_tokens[slot] = min(cap, self.ka_tokens[slot] + (
                at - self.ka_at[slot]) * self.p.keepalives_per_s)
        self.ka_at[slot] = at
        if self.ka_tokens[slot] < HZ:
            self.keepalive_dropped[slot] += 1
            self._note(at, "keepalive dropped", slot)
            return False
        self.ka_tokens[slot] -= HZ
        return True

    def duplicate_reply_allowed(self, slot: int, at: int) -> bool:
        """12.3.10: a re-sent reply to a duplicate keepalive, set T or close
        at most once per 4 s per slot; otherwise the duplicate is ignored."""
        last = self.last_dup_reply[slot]
        if last is not None and at < last + self.p.dup_reply_interval:
            self._note(at, "duplicate reply suppressed", slot)
            return False
        self.last_dup_reply[slot] = at
        return True

    # ── GET_CERT, GET_STATEMENT, OPEN_SESSION ──────────────────────────────

    def _preempt(self, at: int) -> None:
        """An accepted request pre-empts a HOLDING shared object at once
        (12.3.6); a RESEND for it then gets NOT_SUPPORTED, detail 2."""
        if self.shared is not None:
            self._note(at, "held object pre-empted", self.shared.kind)
        self.shared = None

    def _get_cert(self, rf, op_byte, at) -> None:
        payload = bytes(rf.payload)
        try:
            pv.decode_get_cert_payload(payload)
        except pv.MalformedError:
            self._status(at, pv.STATUS_NOT_SUPPORTED, op_byte,
                         pv.DETAIL_MALFORMED)
            return
        if self.shared is not None and \
                self.shared.starter == (op_byte, payload):
            # 12.3.4: an exact repeat of the one-frame request that started
            # the object being sent or held is ignored (R21).
            self._note(at, "repeat of the starting request ignored", op_byte)
            return
        if self.busy():
            self._status(at, pv.STATUS_BUSY, op_byte)
            return
        self._preempt(at)
        self.shared = self._object(SHARED, 0, pv.KIND_CERT, 0x00,
                                   self.device.identity.cert_bytes, at)
        self.shared.starter = (op_byte, payload)
        self._note(at, "accepted", ("GET_CERT", self.shared.toggle))

    def _window_wait(self, last, window, at):
        if last is None or at >= last + window:
            return 0
        return last + window - at

    def _rate_limited(self, at, op_byte, wait) -> None:
        secs = min(255, -(-wait // SECOND))
        self._status(at, pv.STATUS_RATE_LIMITED, op_byte, secs)

    def _get_statement(self, nonce, op_byte, at) -> None:
        if self.busy():
            self._status(at, pv.STATUS_BUSY, op_byte)
            return
        wait = self._window_wait(self.last_sign, self.p.sign_window, at)
        if wait:
            self._rate_limited(at, op_byte, wait)
            return
        self._preempt(at)
        self._note(at, "accepted", ("GET_STATEMENT",))
        self.preparing = PreparedSign(pv.OP_GET_STATEMENT, None, nonce=nonce)
        self.device.begin_sign(at)

    def _open_session(self, req: pv.OpenSession, op_byte, at) -> None:
        """Malformed (reserved bits, a verifier key off the curve or the
        identity: the decoder, before any work, R20), then BUSY, then
        SLOTS_FULL, then the larger of the open and signature windows (P4).
        Accepted: it pre-empts HOLDING before the manifest, ECDH or
        signature (12.3.6 as amended)."""
        if self.busy():
            self._status(at, pv.STATUS_BUSY, op_byte)
            return
        admitted = self.device.hooks.admit(self.device, req, at)
        if admitted is None:
            self._status(at, pv.STATUS_SLOTS_FULL, op_byte)
            return
        wait = max(self._window_wait(self.last_open, self.p.open_window, at),
                   self._window_wait(self.last_sign, self.p.sign_window, at))
        if wait:
            self._rate_limited(at, op_byte, wait)
            return
        slot, t_code = admitted
        if slot not in (0, 1) or self.opens[slot] is not None or \
                self.slot_busy(slot):
            raise ValueError("SessionHooks.admit returned slot %r, which is "
                             "not free" % (slot,))
        self._preempt(at)
        self.last_open = at                         # reaches ECDH: spends it
        eph_d = self.device.hooks.ephemeral_key(self.device, slot, at)
        self._note(at, "accepted", ("OPEN_SESSION", slot, t_code))
        self.preparing = PreparedSign(pv.OP_OPEN_SESSION, None, req=req,
                                      slot=slot, t_code=t_code, eph_d=eph_d)
        self.device.begin_sign(at)

    def finish_sign(self, latched: Latched, at: int) -> None:
        """Latch rule 3 done: compute the signature (spends the signature
        window) and put the object in its buffer."""
        prep, self.preparing = self.preparing, None
        signer = self.device.signer
        self.last_sign = at
        if prep.op == pv.OP_GET_STATEMENT:
            st = signer.sign_plain(latched, prep.nonce)
            self.shared = self._object(SHARED, 0, pv.KIND_STATEMENT,
                                       pv.STATEMENT_PLAIN, st.encode(), at)
            self._note(at, "signed", ("plain", st.manifest.statement_counter,
                                      self.shared.toggle))
            return
        req = prep.req
        st, open_hash, keys = signer.sign_open(
            latched, req.verifier_pub_xy, req.context_hash, prep.eph_d,
            prep.slot, prep.t_code)
        x = self._object(OPEN, prep.slot, pv.KIND_STATEMENT,
                         pv.STATEMENT_OPEN, st.encode(), at)
        self.opens[prep.slot] = x
        self.gated[prep.slot] = True
        self.checkpoints[prep.slot] = None
        self._note(at, "signed", ("open", st.manifest.statement_counter,
                                  x.toggle, prep.slot))
        self.device.hooks.session_opened(self.device, prep.slot, st,
                                         open_hash, keys, req, at)

    def _object(self, where, slot, kind, subtype, obj, at) -> ObjectXfer:
        toggle = self.new_toggle()
        return ObjectXfer(where, slot, kind, toggle, subtype,
                          pv.split_object(kind, toggle, subtype, obj),
                          created=at, seq=self._next_seq())

    # ── RESEND (12.3.3) ────────────────────────────────────────────────────

    def _resend(self, rf, op_byte, at) -> None:
        """Never BUSY and never a new request (R47, P1): the frames the mask
        names join the object's repair frames, behind any unsent first-pass
        frames (R45). Decided in this order:
        malformed (R6, R43), the named object not held (detail 2), an exact
        repeat of the object's last RESEND (ignored, counted once), a mask
        naming no frame of the object (malformed, not counted), the cap
        (RATE_LIMITED 255, P5; a held close is exempt)."""
        payload = bytes(rf.payload)
        try:
            rs = pv.Resend.decode(payload)
        except pv.MalformedError:
            self._status(at, pv.STATUS_NOT_SUPPORTED, op_byte,
                         pv.DETAIL_MALFORMED)
            return
        if rs.kind == pv.KIND_CLOSE:
            target = self.closes[rs.slot]
        elif rs.kind == pv.KIND_STATEMENT and rs.held_open:
            target = self.opens[rs.slot]
        else:
            target = self.shared
            if target is not None and target.kind != rs.kind:
                target = None
        if target is None or target.toggle != rs.toggle:
            self._status(at, pv.STATUS_NOT_SUPPORTED, op_byte,
                         pv.DETAIL_NOT_HELD)
            return
        key = (rf.transfer_id, payload)
        if target.last_resend == key:
            self._note(at, "repeat of the last RESEND ignored", op_byte)
            return
        try:
            frames = rs.frames_of(len(target.frames))
        except pv.MalformedError:
            self._status(at, pv.STATUS_NOT_SUPPORTED, op_byte,
                         pv.DETAIL_MALFORMED)
            return
        if target.where != CLOSE and target.resends >= self.p.resend_cap:
            self._status(at, pv.STATUS_RATE_LIMITED, op_byte, 255)
            return
        target.resends += 1
        target.last_resend = key
        # R45: named frames the first pass has not sent yet are ignored (the
        # pass sends them anyway); the ones already sent queue behind it.
        target.repair |= {f for f in frames if f not in target.unsent}
        self._note(at, "resend", (target.where, target.slot, frames))

    # ── what the session layer hands over ──────────────────────────────────

    def close_accepted(self, slot: int, at: int) -> None:
        """A close was accepted (12.1.10 rule 5): the session ends, so its
        held opening statement and unsent checkpoint go (12.3.6), and the
        device is SENDING until the signed close arrives (P2)."""
        self.closing.add(slot)
        self.end_open(slot, at)

    def submit_close(self, slot: int, obj: bytes, at: int) -> None:
        """The signed close (opaque here), held in the slot's own buffer for
        5 min from now (the completion of its signing, R18) once its first
        pass is over. Its frames rank above every other object's, so it
        pre-empts and suspends an object being sent, and queues behind
        another slot's close."""
        if self.closes[slot] is not None:
            raise ValueError("each session closes once; slot %d's close is "
                             "still held" % slot)
        self.closing.discard(slot)
        self.end_open(slot, at)
        x = self._object(CLOSE, slot, pv.KIND_CLOSE, pv.STATEMENT_CLOSE, obj,
                         at)
        self.closes[slot] = x
        self._note(at, "close held", (slot, x.toggle))

    def release_slot(self, slot: int, at: int) -> None:
        """12.1.10 rule 7: the held close is dropped and the slot is free;
        the held opening statement goes too."""
        self.closes[slot] = None
        self.closing.discard(slot)
        self.end_open(slot, at)
        self._note(at, "released", slot)

    def end_open(self, slot: int, at: int) -> None:
        """The slot's session ended: its held opening statement is released
        and its checkpoints stop (12.3.6)."""
        self.opens[slot] = None
        self.checkpoints[slot] = None
        self.gated[slot] = False

    def queue_checkpoint(self, slot: int, page: bytes, at: int) -> bool:
        """A finished checkpoint page, sent once. Refused (False) unless the
        session layer says the slot is 'open' (so never during the opening
        statement's first pass, 12.3.6: no checkpoint before the verifier
        can check it). If the slot's previous one is still unsent, it is
        replaced: the older is dropped (12.3.7)."""
        o = self.opens[slot]
        if self.device.hooks.slot_state(self.device, slot) != "open" or \
                (o is not None and o.first_pass):
            self._note(at, "checkpoint refused", slot)
            return False
        if self.checkpoints[slot] is not None:
            self._note(at, "checkpoint dropped", slot)
        self.checkpoints[slot] = (self._next_seq(), bytes(page))
        return True

    def queue_notice(self, slot: int, kind: str, page: bytes, at: int,
                     copies: int | None = None) -> None:
        """A first-time notice: state, t_change, start, terminal (3 or 4
        copies), echo (2 or 3) or final (1 to 3). The start notice opens the
        slot's checkpoint gate once its first copy is sent (P15)."""
        if kind not in NOTICE_KINDS:
            raise ValueError("notice kind %r" % kind)
        default = {"echo": self.p.echo_repeats,
                   "final": self.p.final_repeats}.get(kind,
                                                      self.p.notice_repeats)
        copies = default if copies is None else copies
        lo, hi = {"echo": (2, 3), "final": (1, 3)}.get(kind, (3, 4))
        if not lo <= copies <= hi:
            raise ValueError("12.3.7: a %s is sent %d to %d times"
                             % (kind, lo, hi))
        rank = RANK_ECHO_FINAL if kind in ("echo", "final") else RANK_NOTICE
        self.queue.append(QueuedPage(rank, bytes(page), copies, slot, kind,
                                     self._next_seq()))

    def queue_duplicate_reply(self, slot: int, pages, at: int) -> bool:
        """Re-sent replies to a duplicate control frame, ranked last, if the
        slot's duplicate-reply limit allows (12.3.10). Each page once."""
        if not self.duplicate_reply_allowed(slot, at):
            return False
        for page in pages:
            self.queue.append(QueuedPage(RANK_DUPLICATE, bytes(page), 1, slot,
                                         "duplicate", self._next_seq()))
        return True

    # ── outbound: one provenance slot (12.3.7, 12.3.8) ─────────────────────

    def _share_candidate(self):
        """The best item of the share (12.3.8). Queued pages of one rank go
        round robin: the oldest by its last emission (P6). Objects: closes
        in the order they were signed, then the status frame, then opening
        statements oldest first, then the shared object."""
        def page_of(rank):
            qs = [q for q in self.queue if q.rank == rank]
            return min(qs, key=lambda q: q.seq) if qs else None

        for rank in (RANK_ECHO_FINAL, RANK_NOTICE):
            q = page_of(rank)
            if q is not None:
                return "page", q
        close = self._close_candidate()
        if close is not None:
            return "object", close
        if self.status_page is not None:
            return "status", self.status_page
        opens = [o for o in self.opens.values() if o and o.pending]
        if opens:
            return "object", min(opens, key=lambda o: o.seq)
        if self.shared is not None and self.shared.pending:
            return "object", self.shared
        q = page_of(RANK_DUPLICATE)
        if q is not None:
            return "page", q
        return None

    def _close_candidate(self):
        """R46: a close's first pass ranks before the other close's RESEND
        frames (first passes in signing order); when both held closes have
        RESEND frames waiting, one frame from each in turn."""
        firsts = [c for c in self.closes.values() if c and c.first_pass]
        if firsts:
            return min(firsts, key=lambda c: c.seq)
        repairs = [c for c in self.closes.values() if c and c.repair]
        if not repairs:
            return None
        if len(repairs) == 2:
            return next(c for c in repairs if c.slot != self.last_close_repair)
        return repairs[0]

    def _checkpoint_candidate(self):
        """The earliest posted checkpoint across the two slots (P11); a slot
        waits for the first copy of its start notice (P15)."""
        best = None
        for slot in (0, 1):
            c = self.checkpoints[slot]
            if c is None or self.gated[slot]:
                continue
            if best is None or c[0] < best[1][0]:
                best = (slot, c)
        return best

    def claim(self, at: int):
        """A PEEK at the page for the provenance slot at `at` (the carriage
        offers it: FE-C slot 3, 0x0B under C1-C5). None when provenance has
        nothing. `sent()` commits; a second claim without one settles the
        first as transmitted (its bytes may be on the air)."""
        if self._claim is not None:
            self.sent(True, at)
        self.device.advance(at)
        share = self._share_candidate()
        ckpt = self._checkpoint_candidate()
        if share is None and ckpt is None:
            self._claim = None
            return None
        if ckpt is not None and (share is None or self.ckpt_run < 2):
            self._claim = ("ckpt", ckpt[0], ckpt[1][0], share is not None)
            return ckpt[1][1]
        what, item = share
        if what == "page":
            self._claim = ("page", item, item.seq)
            return item.page
        if what == "status":
            self._claim = ("status", item[0])
            return item[1]
        index = item.next_frame()
        self._claim = ("object", item, index)
        return item.frames[index]

    def sent(self, transmitted: bool, at: int) -> None:
        """The claimed page's verdict. A refused page stays pending and
        moves no counter (12.3.11 F3, 12.3.12 C5); so does one whose item
        was dropped or replaced since the claim."""
        c, self._claim = self._claim, None
        if c is None or not transmitted:
            return
        if c[0] == "ckpt":
            # The one-in-three share counts transmitted pages only (P11).
            slot, seq, share_pending = c[1], c[2], c[3]
            if self.checkpoints[slot] is None or \
                    self.checkpoints[slot][0] != seq:
                return
            self.checkpoints[slot] = None
            self.ckpt_run = self.ckpt_run + 1 if share_pending else 0
            return
        if c[0] == "status":
            if self.status_page is None or self.status_page[0] != c[1]:
                return
            self.status_page = None
            self.ckpt_run = 0
            return
        if c[0] == "page":
            q = c[1]
            if not any(q is p for p in self.queue) or q.seq != c[2]:
                return
            self.ckpt_run = 0
            q.sent += 1
            q.seq = self._next_seq()                 # to the back (P6)
            if q.kind == "start" and q.sent == 1:
                self.gated[q.slot] = False
            if q.sent >= q.copies:
                self.queue = [p for p in self.queue if p is not q]
            return
        x, index = c[1], c[2]
        live = any(x is o for o in [self.shared] + list(self.opens.values())
                   + list(self.closes.values()))
        if not live or index not in x.pending:
            return                                   # released meanwhile
        self.ckpt_run = 0
        was_first = x.first_pass
        if index in x.unsent:
            x.unsent.discard(index)
        else:
            x.repair.discard(index)
            if x.where == CLOSE:
                self.last_close_repair = x.slot
        if x.first_emit is None:
            x.first_emit = at
        x.last_emit = at
        if was_first and not x.first_pass and x.where == OPEN:
            self.device.hooks.first_pass_done(self.device, x.slot, at)


# ── The device ──────────────────────────────────────────────────────────────


class Device:
    """A provenance device: identity and signer, the one energy accumulator,
    the measurement state, the latch and the transport. Every event method
    takes the hardware count `at`, non-decreasing; timers due at or before
    it run first (`advance`)."""

    def __init__(self, identity: DeviceIdentity, state: MeasurementState,
                 *, update_period: int, params: ModelParams | None = None,
                 hooks: SessionHooks | None = None, transport_factory=None,
                 one_second_ticks: bool = False):
        self.c64_per_tick = 64 if one_second_ticks else 128
        if not 0 < update_period <= self.boundary(1):
            raise ValueError("12.1.8: the nominal update period U is "
                             "positive and at most one tick")
        self.identity = identity
        self.signer = Signer(identity)
        self.state = state
        self.energy = EnergyModel()
        self.U = update_period
        self.p = params or ModelParams()
        self.hooks = hooks or SessionHooks()
        # A session layer may supply a Transport subclass (no edit here).
        self.transport = (transport_factory or Transport)(self, self.p)
        self.now = 0
        self.next_n = 1                  # B(0) is the boot instant
        self.latched = {0: self._capture(0, 0, "boot")}
        self.last_latched = self.latched[0]

    # ── time ───────────────────────────────────────────────────────────────

    def _at(self, at: int) -> None:
        if at < self.now:
            raise ValueError("events arrive in time order (%d < %d)"
                             % (at, self.now))

    def advance(self, at: int) -> None:
        """Run every timer due at or before `at`, in time order: the
        transport's (partial requests, holds, the rule 3 wait) and the
        session layer's (`SessionHooks.deadlines`)."""
        self._at(at)
        while True:
            mine = [d for d in self.transport.deadlines() if d <= at]
            theirs = [d for d in self.hooks.deadlines(self) if d <= at]
            if not mine and not theirs:
                break
            t = max(min(mine + theirs), self.now)
            self.now = t
            if mine and min(mine) <= t:
                prep = self.transport.preparing
                if prep is not None and prep.deadline is not None and \
                        t >= prep.deadline:
                    self._sign_now(t, expired=True)
                self.transport.expire(t)
            if theirs and min(theirs) <= t:
                self.hooks.on_timer(self, t)
                if any(d <= t for d in self.hooks.deadlines(self)):
                    raise RuntimeError("SessionHooks.on_timer left a "
                                       "deadline at or before %d" % t)
        self.now = at

    def device_time(self, at: int) -> int:
        return device_time(at)

    def tick_at(self, at: int) -> int:
        return c64(at) // self.c64_per_tick

    def boundary(self, tick: int) -> int:
        return tick * self.c64_per_tick * C64_DIV

    def energy_at(self, x: int) -> int:
        return self.energy.at(x)

    # ── the latch (12.1.8) ─────────────────────────────────────────────────

    def _capture(self, n: int, at: int, rule: str) -> Latched:
        s = self.state
        return Latched(n % U32, self.energy.at(self.boundary(n)), at, rule, s.cls,
                       s.vouch, s.source, s.upstream, s.record(n % U32))

    def _latch(self, n: int, at: int, rule: str) -> None:
        lt = self._capture(n, at, rule)
        self.latched[n] = lt
        self.last_latched = lt
        self.next_n = n + 1
        self.hooks.on_latch(self, lt)

    def crossed(self, at: int) -> list:
        """Boundaries crossed by `at` and not yet latched, in order."""
        last = self.tick_at(at)
        return list(range(self.next_n, last + 1))

    def latch_crossed(self, at: int, rule: str = "settings") -> None:
        """Rules 4 and the close: latch every crossed boundary now, with the
        energy credited by the updates processed so far."""
        for n in self.crossed(at):
            self._latch(n, at, rule)

    def update(self, at: int, value: int, dt: int, end: int | None = None
               ) -> None:
        """A measurement update processed at `at`, covering [end - dt, end]
        (end defaults to `at`). Rule 1: every unlatched boundary at or
        before `end` is latched before anything else, exactly apportioned."""
        self.advance(at)
        end = at if end is None else end
        if end > at:
            raise ValueError("an update is processed after its interval ends")
        self.energy.credit(Update(at, end, dt, value))
        for n in self.crossed(at):
            if self.boundary(n) > end:
                break
            self._latch(n, at, "update")
        self._sign_ready(at)

    def transmit(self, at: int) -> None:
        """A transmit event on the serving channel. Rule 2: while a session
        is open, every crossed boundary whose B(n) + U has passed with no
        processed update covering it is latched now (P12)."""
        self.advance(at)
        if not self.hooks.sessions_open(self):
            return
        for n in self.crossed(at):
            if at < self.boundary(n) + self.U:
                break
            self._latch(n, at, "transmit")
        self._sign_ready(at)

    # ── rule 3: signing ────────────────────────────────────────────────────

    def begin_sign(self, at: int) -> None:
        """Before taking the manifest the device latches every boundary
        already crossed. For the last one, when no update has covered it,
        it waits at most min(U, 1 s) after it for the covering update."""
        crossed = self.crossed(at)
        prep = self.transport.preparing
        if not crossed:
            self._sign_now(at, expired=False)
            return
        last = crossed[-1]
        for n in crossed[:-1]:
            self._latch(n, at, "sign")
        deadline = self.boundary(last) + min(self.U, SECOND)
        if at >= deadline:
            self._latch(last, at, "sign")
            self._sign_now(at, expired=False)
            return
        self._sign_boundary = last
        prep.deadline = deadline
        self.transport._note(at, "sign waits", deadline)

    _sign_boundary = -1

    def _sign_ready(self, at: int) -> None:
        """A statement waiting on rule 3 signs as soon as the boundary it
        waits for is latched (by its covering update, or by any other
        rule)."""
        prep = self.transport.preparing
        if prep is not None and prep.deadline is not None and \
                self.next_n > self._sign_boundary:
            self._sign_now(at, expired=False)

    def _sign_now(self, at: int, expired: bool) -> None:
        if expired:
            self.latch_crossed(at, "sign")
        self.transport.finish_sign(self.last_latched, at)

    # ── rule 4: settings, vouch, source, calibration, dev_norm ─────────────

    def change(self, at: int, **fields) -> None:
        """A change to settings fields, vouch or source (12.1.8 rule 4 and
        epoch rule 1). Latch first, then apply at once, then bump."""
        self.advance(at)
        s = self.state
        allowed = set(SETTINGS_FIELDS) | {"vouch", "source", "upstream",
                                          "cal_method", "cal_over_air"}
        unknown = set(fields) - allowed
        if unknown:
            raise ValueError("not a settings field: %s" % sorted(unknown))
        changed = {k: v for k, v in fields.items()
                   if getattr(s, k) != (tuple(v) if k == "field_status"
                                        else v)}
        if not changed:
            return
        self.latch_crossed(at, "settings")
        for k, v in changed.items():
            setattr(s, k, tuple(v) if k == "field_status" else v)
        s._vouch_bit2()
        s.bump(at, c64_per_tick=self.c64_per_tick)
        s.record(self.tick_at(at))       # validates the new state
        self.hooks.on_state_change(self, at)
        self._sign_ready(at)

    def calibrate(self, at: int, method: int, *, over_air: bool,
                  persisted: bool = True) -> None:
        """A triggered calibration (epoch rule 2), local or over the air
        (calibration state bit 5)."""
        self.advance(at)
        self.latch_crossed(at, "settings")
        s = self.state
        s.cal_method = method
        s.cal_over_air = 1 if over_air else 0
        s.calibration = Calibration(tick=self.tick_at(at), persisted=persisted)
        s.bump(at, c64_per_tick=self.c64_per_tick)
        s.record(self.tick_at(at))
        self.hooks.on_state_change(self, at)
        self._sign_ready(at)

    def dev_norm(self, at: int, value: int) -> None:
        """A dev_norm sample. One that bumps the epoch (availability,
        movement beyond the threshold from the reference, vouch bit 2) is a
        change and latches first; one that does not just drifts (P8)."""
        self.advance(at)
        pv._s8(value, "dev_norm")
        s = self.state
        if s.would_bump_dev_norm(value):
            self.latch_crossed(at, "settings")
            s.dev_norm = value
            s._vouch_bit2()
            s.bump(at, c64_per_tick=self.c64_per_tick)
        else:
            s.dev_norm = value
        self.hooks.on_state_change(self, at)
        self._sign_ready(at)

    def state_manifest(self, at: int) -> Latched:
        """The state in effect at `at` (for a close, 12.1.8 "Close"): call
        latch_crossed(at, 'close') first. Use the device's tick at that instant,
        energy E(at)."""
        n = self.tick_at(at)
        s = self.state
        return Latched(n % U32, self.energy.at(at), at, "close", s.cls,
                       s.vouch, s.source, s.upstream, s.record(n % U32))

    # ── carriage passthrough ───────────────────────────────────────────────

    def receive(self, frame: bytes, at: int) -> None:
        self.advance(at)
        self.transport.receive(frame, at)

    def claim(self, at: int):
        return self.transport.claim(at)

    def sent(self, transmitted: bool, at: int) -> None:
        self.advance(at)
        self.transport.sent(transmitted, at)


# ── 12.3.11 The FE-C five-message group ─────────────────────────────────────

FEC_PERIOD = 8192                # counts per message at 4 Hz
FEC_COMMON_GROUP = 13            # every 13th group: slots 3, 4 = pages 80, 81
CLASS_STATUS, CLASS_REQUEST, CLASS_PROV = 0, 1, 2
PROV_PAGE = "prov"


class FecSchedule:
    """The FE-C master's slot choice (12.3.11), message by message: slots 0
    and 1 page 16, slots 2 and 3 the equipment page (25 trainer, 19
    treadmill), slot 4 the settings pages (17, alternating with 18 when
    metabolic); every 13th group is the common-page group (slot 3 page 80,
    slot 4 page 81). Slot 3 of any other group is AVAILABLE and shared by
    page 71, the on-request page and provenance: F2 when provenance has
    nothing pending, F3's round robin when it has."""

    def __init__(self, equipment_page=25, metabolic=False,
                 common_group=FEC_COMMON_GROUP, attached=True):
        self.equipment_page = equipment_page
        self.metabolic = metabolic
        self.common_group = common_group
        self.message = 0
        self.status_pending = False
        self.on_request_left = 0
        self.on_request_page = None
        self.last = CLASS_PROV           # F3: the first round starts at 71
        # A provenance source is attached (the trainer's slot-3 client). With
        # none attached the slot is chosen as with provenance off and the
        # round-robin order does not move (F3, R31).
        self.attached = attached
        self.settings_metabolic = False

    @property
    def group(self) -> int:
        return self.message // 5

    @property
    def slot(self) -> int:
        return self.message % 5

    def common(self) -> bool:
        return self.group % self.common_group == self.common_group - 1

    def available_slot3(self) -> bool:
        return self.slot == 3 and not self.common()

    def command(self) -> None:
        """A control command arrived: page 71 becomes pending (a second
        command before it is sent supersedes it, R24)."""
        self.status_pending = True

    def request(self, page: int, count: int = 1) -> None:
        """A page 70 request: one on-request slot (a second replaces it)."""
        self.on_request_page = page
        self.on_request_left = count

    def _own_page(self):
        s = self.slot
        if s in (0, 1):
            return 16
        if s in (2, 3):
            if self.common() and s == 3:
                return 80
            return self.equipment_page
        if self.common():
            return 81
        return 18 if (self.metabolic and self.settings_metabolic) else 17

    def next(self, prov_pending: bool, write_ok: bool = True) -> dict:
        """The page of the next message. `prov_pending`: provenance has a
        page to send (the transport's claim() is not None). Returns
        {message, slot, group, page, cls, on_air} where `cls` names the
        slot-3 class that took the slot, and `on_air` is what the radio
        sends: a refused write is rewritten with the slot's own page before
        the message leaves (R32)."""
        rec = {"message": self.message, "slot": self.slot,
               "group": self.group, "cls": None}
        own = self._own_page()
        page = own
        if self.available_slot3():
            pending = {CLASS_STATUS: self.status_pending,
                       CLASS_REQUEST: self.on_request_left > 0,
                       CLASS_PROV: bool(prov_pending)}
            take = None
            prov_pending = bool(prov_pending) and self.attached
            pending[CLASS_PROV] = prov_pending
            if not prov_pending:
                if pending[CLASS_STATUS]:
                    take = CLASS_STATUS              # F2: provenance-off
                elif pending[CLASS_REQUEST]:
                    take = CLASS_REQUEST
            else:
                for k in (1, 2, 3):                 # F3 round robin
                    c = (self.last + k) % 3
                    if pending[c]:
                        take = c
                        break
            if take == CLASS_STATUS:
                page = 71
                self.status_pending = False          # consumed when encoded
            elif take == CLASS_REQUEST:
                page = self.on_request_page
                self.on_request_left -= 1
            elif take == CLASS_PROV:
                page = PROV_PAGE
            if take is not None and self.attached:
                self.last = take                     # refused counts as taken
            rec["cls"] = take
        elif self.slot == 4 and not self.common():
            if self.metabolic:
                self.settings_metabolic = not self.settings_metabolic
        rec["page"] = page
        rec["on_air"] = page if write_ok else own
        rec["prov_sent"] = page == PROV_PAGE and write_ok
        self.message += 1
        return rec


def fec_case23(step_message: int, messages: int = 520,
               command_every: int = 4, prov_pending=lambda m: True,
               before: int = 800, after: int = 250,
               common_group: int = FEC_COMMON_GROUP) -> dict:
    """Race acceptance case 23 on the FE-C schedule: the trainer steps from
    `before` to `after` W at message `step_message` (its position in the
    five-message group is step_message % 5), with a control command every
    `command_every` messages (4 = 1 Hz) and verification active
    (`prov_pending`). One measurement update per message carries the power
    the next page 25 reports. Returns the schedule, every page-25 message
    with the power it carries, the longest gap between page-25 messages in
    seconds (the receipt's event term) and the step's latency."""
    fec = FecSchedule(common_group=common_group)
    rows, p25 = [], []
    for m in range(messages):
        if command_every and m % command_every == 0:
            fec.command()
        rec = fec.next(prov_pending(m))
        power = before if m < step_message else after
        rec["t"] = m * FEC_PERIOD
        if rec["on_air"] == 25:
            rec["power"] = power
            p25.append((m, power))
        rows.append(rec)
    gaps = [b[0] - a[0] for a, b in zip(p25, p25[1:])]
    first_after = next(m for m, w in p25 if m >= step_message)
    return {"rows": rows, "page25": p25,
            "longest_gap_messages": max(gaps),
            "longest_gap_s": max(gaps) * FEC_PERIOD / HZ,
            "step_latency_messages": first_after - step_message,
            "page71_waits": _waits(rows, 71, command_every)}


def _waits(rows, page, command_every) -> list:
    """Messages page 71 waited after becoming pending (commands every
    `command_every` messages; a superseded status is not a wait)."""
    out, pending_since = [], None
    for r in rows:
        m = r["message"]
        if command_every and m % command_every == 0 and pending_since is None:
            pending_since = m
        if r["page"] == page and pending_since is not None:
            out.append(m - pending_since)
            pending_since = None
    return out


# ── 12.3.12 Bicycle Power: C1 to C5 ─────────────────────────────────────────

POWER_PERIOD = 8182              # counts per message
POWER_CYCLE = 121


class PowerSchedule:
    """A power-only 0x0B master's scheduled page per slot (12.3.12): page
    0x10 by default, page 80 at m = 119, page 81 at m = 120 of the
    121-message cycle, page 82 at the provenance-off slots given, a
    calibration response at the slots the provenance-off run gives. A
    provenance page only ever replaces a page 0x10, never in m = 117, 118,
    0, 1 or within three slots of a page 82 (C2), at most one in any four
    consecutive slots counting a page the radio repeated after a refused
    write (C1), and never during a calibration exchange (C4)."""

    def __init__(self, page82=(), cal_requests=(), cal_responses=()):
        self.page82 = frozenset(page82)
        self.cal_requests = sorted(cal_requests)
        self.cal_responses = frozenset(cal_responses)
        self.slot = 0
        self.last_prov = None            # slot of the last provenance page
        self.exchanges = self._exchanges()

    def _exchanges(self) -> list:
        """(start, end) slot ranges with no provenance (C4): from the slot
        after a request to three slots after its last response, at most 8
        slots (2 s) after it; a request within 41 slots (10 s) of the
        previous exchange's start opens none."""
        out, last_start = [], None
        responses = sorted(self.cal_responses)
        for r in self.cal_requests:
            if last_start is not None and r - last_start < 41:
                continue
            last_start = r
            mine = [x for x in responses if r < x <= r + 8]
            end = min((mine[-1] + 3) if mine else r + 8, r + 8)
            out.append((r + 1, end))
        return out

    def base_page(self, s: int):
        m = s % POWER_CYCLE
        if s in self.cal_responses:
            return 1
        if m == 119:
            return 80
        if m == 120:
            return 81
        if s in self.page82:
            return 82
        return 0x10

    def allowed(self, s: int) -> bool:
        if self.base_page(s) != 0x10:
            return False
        if s % POWER_CYCLE in (117, 118, 0, 1):
            return False
        if any(abs(s - p) <= 3 for p in self.page82):
            return False
        if self.last_prov is not None and s - self.last_prov < 4:
            return False
        return not any(a <= s <= b for a, b in self.exchanges)

    def next(self, prov_pending: bool, write_ok: bool = True,
             prev_on_air=None) -> dict:
        s = self.slot
        page = self.base_page(s)
        prov = bool(prov_pending) and self.allowed(s)
        if prov:
            page = PROV_PAGE
        on_air = page if write_ok else prev_on_air
        if on_air == PROV_PAGE:
            self.last_prov = s           # a repeat counts for C1
        self.slot += 1
        return {"slot": s, "m": s % POWER_CYCLE, "page": page,
                "on_air": on_air, "prov_sent": prov and write_ok,
                "t": s * POWER_PERIOD}


def power_page_gaps(rows) -> list:
    """Slot differences between consecutive scheduled page 0x10."""
    s = [r["slot"] for r in rows if r["page"] == 0x10]
    return [b - a for a, b in zip(s, s[1:])]


__all__ = [n for n in dir() if not n.startswith("_")]
