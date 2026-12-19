#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The reference devices of the Equipment Component Service conformance run.

One registry, used by the trace runner (tools/ec_trace_runner.py) and by the
simulator's on-air entries (tools/ant_sim.py ``ec-*`` profiles). Every device
is a tools/ant_component.py component built with a fixed configuration; this
module adds no codec and no state machine of its own.

- docs/radiant-future-components.md section 6, devices 1-7, and the fan of
  section 12.12;
- docs/radiant-shifting.md section 11, devices 1-5 (the levers are
  controller-side: ``LEVERS`` holds their controls, and the simulator drives
  a gear changer with them in-process);
- the dropper (powered and passive) and suspension (fork and shock) of
  docs/radiant-actuator.md Part 3;
- the seven strength device classes of docs/radiant-strength.md 1.2.

``build(name, clock=None, **overrides)`` returns the component.
``REFERENCE[name]`` is a ``Reference``: kind, configuration, the document
and section, what it exercises, and an optional ``script(component, t_s)``
the simulator calls once per message to keep the device doing something
on the air.

Standard library only.
"""

from __future__ import annotations

import dataclasses
import importlib.util
import sys
from pathlib import Path

_HERE = Path(__file__).resolve().parent


def _load(name):
    if name in sys.modules:
        return sys.modules[name]
    spec = importlib.util.spec_from_file_location(name, _HERE / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


A = _load("ant_component")

FC = "docs/radiant-future-components.md"
SH = "docs/radiant-shifting.md"
AC = "docs/radiant-actuator.md"
ST = "docs/radiant-strength.md"


@dataclasses.dataclass
class Reference:
    kind: str                     # ant_component kind name
    doc: str
    section: str
    exercises: str
    config: dict = dataclasses.field(default_factory=dict)
    params: dict = dataclasses.field(default_factory=dict)   # after build
    script: object = None         # script(component, t_s) for the simulator
    lever: str = None             # the in-process lever that drives it


# --------------------------------------------------------------------------
# Simulator scripts: what each device does on the air when nothing commands
# it. Deterministic in t (seconds since the start).
# --------------------------------------------------------------------------

def _every(c, t, period, key):
    """True once per `period` seconds (the first call at t >= period)."""
    n = int(t // period)
    last = getattr(c, "_sim_" + key, 0)
    if n > last:
        setattr(c, "_sim_" + key, n)
        return True
    return False


def _brake_switch(c, t):
    if _every(c, t, 2.0, "lever"):
        c.lever(int(t // 2.0) % 2 == 1)


def _brake_abs(c, t):
    if _every(c, t, 3.0, "apply"):
        on = int(t // 3.0) % 2 == 1
        c.apply(on, effort=60 if on else 0)
        if on:
            c.abs_cycle()
            c.abs_cycle()
        else:
            c.abs_end()


def _vent(c, t):
    if _every(c, t, 10.0, "move"):
        c.local_move(100 if int(t // 10.0) % 2 else 0)


def _panel(c, t):
    c.hear_input(1, 900 + int(100 * (t % 10)), source=1, age_ms=40)
    if _every(c, t, 8.0, "auto"):
        c.automatic_change(80 if int(t // 8.0) % 2 else 20, A.DR_SPEED,
                           trigger=1)


def _tire(c, t):
    if _every(c, t, 1.0, "measure"):
        c.measure(c.pressure)


def _fan(c, t):
    if _every(c, t, 15.0, "speed"):
        c.local_speed((33, 67, 100, 0)[int(t // 15.0) % 4])


def _strength_reps(c, t):
    """An attempt every 0.5 s (the 120 a minute floor of 4.6), sets of 10
    with a 5 s rest."""
    cycle = t % 10.0
    if cycle < 5.0 and _every(c, t, 0.5, "rep"):
        c.attempt(mcv=500 + int(50 * cycle), hold=c.kind_hold)
    elif cycle >= 5.0 and c.current is not None:
        c.end_set(A.SET_END_LOCAL)


def _strength_holds(c, t):
    cycle = t % 20.0
    if cycle < 12.0 and _every(c, t, 6.0, "hold"):
        c.attempt(mcv=0xFFFE, hold=True, isometric_10ms=500, peak_force=650,
                  mean_force=480)
    elif cycle >= 12.0 and c.current is not None:
        c.end_set(A.SET_END_LOCAL)


def _gc_from_lever(c, t):
    """A two-button lever pressing harder, harder, easier, easier."""
    lever = getattr(c, "_sim_lever", None)
    if lever is None or not _every(c, t, 1.5, "press"):
        return
    step = int(t // 1.5) % 4
    control = 0 if step < 2 else 1
    lever.tap(control)


def _dropper(c, t):
    if _every(c, t, 6.0, "release"):
        c.set_force(-1 if int(t // 6.0) % 2 else 1)


def _suspension(c, t):
    if _every(c, t, 5.0, "setting"):
        c.automatic_change(c.settings[int(t // 5.0) % len(c.settings)][0],
                           A.DR_TERRAIN)


# --------------------------------------------------------------------------
# The registry
# --------------------------------------------------------------------------

_STRENGTH_BASE = A.FB_PARAMETERS | A.FB_HISTORY | (1 << 23) | (1 << 28)


def _sbits(*bits):
    out = _STRENGTH_BASE
    for b in bits:
        out |= 1 << b
    return out


def _sdecl(method, basis, rate=None, limits=None):
    """Declarations 16 and 22 (M), 17, 20 and 21 for a velocity device
    (`rate`: sample rate and accuracy), 18 for a machine (`limits`: load in
    1/16 kg, force in N); 23 is the model's own (strength 4.5, 5)."""
    out = {16: dict(zip(("method", "mount", "axis", "power_basis"), method)),
           22: dict(zip(("basis", "where", "source"), basis))}
    if rate is not None:
        out[17] = {"sample_rate_hz": rate[0], "velocity_accuracy": rate[1]}
        out[20] = {}
        out[21] = {}
    if limits is not None:
        out[18] = {"max_load": limits[0], "max_force": limits[1]}
    return out


REFERENCE = {
    # future-components section 6 -------------------------------------
    "brake-lever-switch": Reference(
        "brake", FC, "§6 device 1",
        "The minimum brake: demand from a switch only; engagement and "
        "effort not supported",
        dict(abs_fitted=False, demand_source=1, engagement_source=0xFD,
             effort_source=0xFD, position=0x0201),
        script=_brake_switch),
    "brake-hydraulic-abs": Reference(
        "brake", FC, "§6 device 2",
        "Demand, engagement and effort apart; ABS episodes and cycles; "
        "summaries",
        dict(abs_fitted=True, demand_source=1, engagement_source=1,
             effort_source=2, effort_full_scale=8000, position=0x0101),
        script=_brake_abs),
    "aero-helmet-vent": Reference(
        "aero", FC, "§6 device 3",
        "Open loop (basis assumed), discrete positions, fallback open, lock",
        dict(discrete=[(4, 0), (3, 100)], feedback=0, fallback_position=100,
             lock_position=100, element_type=1, rate_pct_ms=0.2),
        script=_vent),
    "aero-panel": Reference(
        "aero", FC, "§6 device 4",
        "Measured position, asymmetric motion times, automatic mode with "
        "input records: its own sensors and a bound speed sensor (2.13)",
        dict(feedback=2, resolution=1, rate_pct_ms=0.1, rate_home_pct_ms=0.2,
             element_type=2, input_records=True, fallback_position=0,
             lock_position=0,
             effects=(0x04, 0x01)),   # 4.3: side force rises, drag falls
        script=_panel),
    "tire-reservoir": Reference(
        "tire", FC, "§6 device 5",
        "Both directions, reservoir page, static-only measurement with a "
        "settle time",
        dict(source=A.SRC_RESERVOIR, inflate=True, deflate=True,
             static_only=True, settle_ms=2000, pressure=3000.0,
             inflate_rate=100.0, deflate_rate=200.0, position=0x0101),
        params={16: 1500, 17: 6000}, script=_tire),
    "tire-wheel-pump": Reference(
        "tire", FC, "§6 device 6",
        "Pending: waiting for wheel speed, expiry, direction not supported "
        "on deflate",
        dict(source=A.SRC_WHEEL_PUMP, inflate=True, deflate=False,
             min_wheel_speed=30, pressure=2500.0, inflate_rate=20.0,
             position=0x0201),
        params={16: 1500, 17: 6000}, script=_tire),
    "tire-deflate-vent": Reference(
        "tire", FC, "§6 device 7",
        "Direction not supported on inflate; a preset with device 6 that "
        "completes partially",
        dict(source=A.SRC_OTHER, inflate=False, deflate=True,
             pressure=3500.0, deflate_rate=50.0, position=0x0101),
        params={16: 1500, 17: 6000}, script=_tire),
    "fan-three-speed": Reference(
        "fan", FC, "§12.12",
        "A three-speed mains fan, open loop: rounding up, no battery, STEP "
        "at both ends, an override from its own controls, stop after T on "
        "communication loss",
        dict(steps=3, feedback=0, battery=None, oscillation=False,
             comm_loss=A.COMM_SAFE_AFTER_T, comm_loss_t_s=30),
        script=_fan),
    # shifting section 11 ---------------------------------------------
    "shift-lever-two-button": Reference(
        "gear_changer", SH, "§11 device 1",
        "A two-button lever (inputs, holds, a lost release, a retried "
        "press, a battery swap), driving a 12-speed rear in-process",
        dict(gc_type=A.GC_REAR, gear_count=12, gear=4,
             stationary_shift=False),
        script=_gc_from_lever, lever="lever-two-button"),
    "shift-lever-one-button": Reference(
        "gear_changer", SH, "§11 device 2",
        "One-button levers, left and right (the chord), driving a primary "
        "rear in-process",
        dict(gc_type=A.GC_REAR, gear_count=12, gear=4, primary=True,
             stationary_shift=False),
        script=_gc_from_lever, lever="lever-one-button-right"),
    "shift-rear-primary": Reference(
        "gear_changer", SH, "§11 device 3",
        "Rear derailleur with the primary function: the default map, "
        "multi-shift, limits, forwarding",
        dict(gc_type=A.GC_REAR, gear_count=12, gear=4, primary=True,
             max_per_command=3, stationary_shift=False),
        script=_gc_from_lever, lever="lever-two-button"),
    "shift-front-other-maker": Reference(
        "gear_changer", SH, "§11 device 4",
        "A front member driven by standard commands; trim from a heard "
        "rear gear; a stale rear gear",
        dict(gc_type=A.GC_FRONT, gear_count=2, gear=0, max_gears=2,
             accepts_routed=True, trim_steps=3, stationary_shift=False,
             devnum=0x2345),
        script=_gc_from_lever, lever="lever-two-button"),
    "shift-hub": Reference(
        "gear_changer", SH, "§11 device 5",
        "A hub gear: shifts while stationary, a ratio table, no group",
        dict(gc_type=A.GC_HUB, gear_count=8, gear=0, max_gears=14,
             shift_time_ms=150, stationary_shift=True,
             gear_table=[(1, r) for r in (527, 644, 748, 851, 975, 1092,
                                          1218, 1360)]),
        script=_gc_from_lever, lever="lever-two-button"),
    # actuator Part 3 --------------------------------------------------
    "dropper-powered": Reference(
        "dropper", AC, "§24 (post type 3)",
        "A powered post: moves both ways to a target, position sensing",
        dict(post_type=3, position_sensing=True, travel=1700),
        script=_dropper),
    "dropper-passive": Reference(
        "dropper", AC, "§24 (post type 1)",
        "A hydraulic post with an electric valve: release only, the rider's "
        "weight or the spring moves it",
        dict(post_type=1, position_sensing=True, travel=1500),
        script=_dropper),
    "suspension-fork": Reference(
        "suspension", AC, "§25 (element type 1)",
        "A fork with open, pedal, firm and lock settings",
        dict(settings=((0, 0), (1, 1), (2, 2), (3, 3)),
             fallback_setting=A.SEM_OPEN, element_type=1),
        script=_suspension),
    "suspension-shock": Reference(
        "suspension", AC, "§25 (element type 2)",
        "A rear shock with open, pedal and firm",
        dict(settings=((0, 0), (1, 1), (2, 2)), fallback_setting=A.SEM_OPEN,
             element_type=2, devnum=0x1235),
        script=_suspension),
    # strength 1.2 ----------------------------------------------------
    "strength-rep-counter": Reference(
        "strength", ST, "§1.2 class 1",
        "Reps and sets from motion; knows no load",
        dict(features=_sbits(17), declarations=_sdecl(
            (6, 3, 2, 0), (0, 0, 1))), script=_strength_reps),
    "strength-bar-imu": Reference(
        "strength", ST, "§1.2 class 2",
        "Velocity, ROM and phase timing from an IMU; told the load",
        dict(features=_sbits(16, 17, 21, 29), declarations=_sdecl(
            (1, 1, 1, 2), (1, 1, 1), rate=(500, 0xFFFF))),
        script=_strength_reps),
    "strength-lpt": Reference(
        "strength", ST, "§1.2 class 3",
        "A linear position transducer: displacement and velocity directly; "
        "accepts Record External Load",
        dict(features=_sbits(16, 17, 19, 21, 24), declarations=_sdecl(
            (3, 1, 1, 2), (1, 1, 1), rate=(50, 0xFFFF))),
        script=_strength_reps),
    "strength-flywheel": Reference(
        "strength", ST, "§1.2 class 4",
        "A flywheel sensor: power concentric and eccentric, no load in kg",
        dict(features=_sbits(16, 17, 19, 26, 30), declarations=_sdecl(
            (5, 6, 2, 1), (0, 0, 3), rate=(1000, 0xFFFF))),
        script=_strength_reps),
    "strength-machine": Reference(
        "strength", ST, "§1.2 class 5",
        "A motorised machine (no control in v1): force and position per "
        "side, the load it produces",
        dict(features=_sbits(16, 17, 18, 19, 20, 24), two_sided=True,
             declarations=_sdecl((4, 2, 2, 3), (3, 3, 2), rate=(100, 0xFFFF),
                                 limits=(3520, 2200))),
        script=_strength_reps),
    "strength-pneumatic": Reference(
        "strength", ST, "§1.2 class 6",
        "A pneumatic gym machine: velocity, power and force per rep, the "
        "load it sets",
        dict(features=_sbits(16, 18, 19, 24), declarations=_sdecl(
            (0, 3, 2, 1), (4, 2, 4), limits=(4800, 3000))),
        script=_strength_reps),
    "strength-force-gauge": Reference(
        "strength", ST, "§1.2 class 7",
        "An isometric force gauge: each hold an attempt, peak and mean "
        "force, hold time",
        dict(features=_sbits(18, 29), never_partial=True,
             declarations=_sdecl((9, 6, 0, 0), (0, 0, 0))),
        script=_strength_holds),
}

# The levers of shifting section 11 (controller side). Controls are
# (control id, function); side 1 left, 2 right, 0 none declared.
LEVERS = {
    "lever-two-button": {"doc": SH, "section": "§11 device 1", "side": 2,
                         "controls": [(0, A.FN_HARDER), (1, A.FN_EASIER)]},
    "lever-one-button-left": {"doc": SH, "section": "§11 device 2", "side": 1,
                              "controls": [(0, A.FN_UNASSIGNED)]},
    "lever-one-button-right": {"doc": SH, "section": "§11 device 2",
                               "side": 2, "controls": [(0, A.FN_UNASSIGNED)]},
    "lever-one-button-none": {"doc": SH, "section": "§11 trial 1", "side": 0,
                              "controls": [(0, A.FN_UNASSIGNED)]},
    "lever-four-button": {"doc": SH, "section": "§11 trial 2", "side": 2,
                          "controls": [(0, A.FN_HARDER), (1, A.FN_EASIER),
                                       (2, A.FN_FRONT_HARDER),
                                       (3, A.FN_FRONT_EASIER)]},
}

# A multi-component pod (apps/remote CONFIG_REMOTE_MULTI, rm_multi.h): one
# route per control, never two (shifting 3.6 rule 2, dual-radio 5.4).
GEAR_CHANGER = 0x67
GC_FRONT = 2       # declaration 16 byte 2: a front derailleur
GC_UNKNOWN = 0xFF  # not heard yet
ROUTE_NONE = 0xFF


def lever_route(function, device_types, gc_types):
    """The pairing a pod's control with `function` goes to by default, or
    ROUTE_NONE. device_types[i] is pairing i's component (0: not paired),
    gc_types[i] its declaration 16 type when it is a gear changer
    (GC_UNKNOWN until heard). The C rule is rm_route_rule() in
    apps/remote/src/rm_multi.c; apps/remote/tests/multi checks it against
    tools/gen_lever_route_vectors.py's vectors of this function.

    - front functions (0x12-0x14): the gear changer known to be a front;
      else the first gear changer; else none;
    - harder, easier, adjust: the first gear changer not known to be a
      front; else the first gear changer; else none;
    - primary, increase, decrease, mode: the first pairing that is not a
      gear changer; else none (OWNER-PENDING: or the first pairing);
    - anything else: the first pairing (OWNER-PENDING: or none).
    """
    paired = [i for i, t in enumerate(device_types) if t]
    gcs = [i for i in paired if device_types[i] == GEAR_CHANGER]
    fronts = [i for i in gcs if gc_types[i] == GC_FRONT]
    rears = [i for i in gcs if gc_types[i] != GC_FRONT]
    others = [i for i in paired if device_types[i] != GEAR_CHANGER]

    def first(*lists):
        for lst in lists:
            if lst:
                return lst[0]
        return ROUTE_NONE

    if A.FN_FRONT_HARDER <= function <= A.FN_FRONT_TOGGLE:
        return first(fronts, gcs)
    if function in (A.FN_HARDER, A.FN_EASIER, A.FN_ADJUST):
        return first(rears, gcs)
    if A.FN_PRIMARY <= function <= A.FN_MODE:
        return first(others)
    return first(paired)


def build(name, clock=None, **overrides):
    """The reference component `name`, on `clock` (a FakeClock)."""
    ref = REFERENCE[name]
    config = dict(ref.config)
    config.update(overrides)
    component = A.make_component(ref.kind, clock=clock or A.FakeClock(),
                                 **config)
    component.params.update(ref.params)
    component.reference = name
    if ref.kind == "strength":
        component.kind_hold = name == "strength-force-gauge"
    return component


def describe_records(key, side, controls):
    """The Describe Controller records of actuator 16.4 for a lever with
    these controls and identity `key` (its first four bytes)."""
    flat = [x for pair in controls for x in pair]
    if len(flat) % 6:
        flat += [0xFF] * (6 - len(flat) % 6)
    out = [{"opcode": A.OP_DESCRIBE, "record": 0, "b1": 1,
            "b2": side | len(controls) << 2, "b3": 0, "b4": 1, "b5": 0,
            "b6": 1}]
    for r in range(len(flat) // 6):
        chunk = flat[6 * r:6 * r + 6]
        out.append({"opcode": A.OP_DESCRIBE, "record": r + 1, "b1": chunk[0],
                    "b2": chunk[1], "b3": chunk[2], "b4": chunk[3],
                    "b5": chunk[4], "b6": chunk[5]})
    ident = bytes(key)[:4]
    out.append({"opcode": A.OP_DESCRIBE, "record": 7, "b1": ident[0],
                "b2": ident[1], "b3": ident[2], "b4": ident[3], "b5": 0xFF,
                "b6": 0xFF})
    return out


class InProcessLever:
    """A RadiANT lever paired to a component in-process, for the
    simulator's on-air entries: one tap is pressed then released."""

    def __init__(self, component, name, key=bytes(range(16))):
        lev = LEVERS[name]
        component.open_window(A.WINDOW_REMOTE)
        index = component.pair_radiant(key)
        if index < 0:
            raise RuntimeError("lever pairing refused: %d" % index)
        self.ctl = A.RadiantController(key, index, component.device_type,
                                       component.devnum, component.clock,
                                       component=component)
        for rec in describe_records(key, lev["side"], lev["controls"]):
            self.ctl.send(rec)
        self.ctl.send({"opcode": A.OP_REQUEST_CONTROL,
                       "description_revision": 1, "battery": 90,
                       "battery_status": 0})
        self.functions = dict(lev["controls"])
        self.press_id = {}

    def tap(self, control):
        pid = (self.press_id.get(control, 0) + 1) & 0xFF
        self.press_id[control] = pid
        for action in (A.ACT_PRESSED, A.ACT_RELEASED):
            self.ctl.send({"opcode": A.OP_INPUT, "request_sequence": 0,
                           "control_id": control,
                           "function": self.functions.get(control, 0),
                           "action": action, "press_id": pid,
                           "press_age_10ms": 0})


def attach_lever(component, name):
    """Pair the lever `name` in-process (the simulator's gear changers)."""
    component.confirm_stationary()
    component._sim_lever = InProcessLever(component, name)
    return component._sim_lever
