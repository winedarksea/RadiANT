# Equipment Component scenario traces

The scenario traces of
[future-components section 6](../../../../docs/radiant-future-components.md#6-conformance-simulator-and-the-acceptance-criterion):
timed inputs to the reference devices, with the outcomes and the bytes they
must produce, on both radio bindings. They are replayed by
`tools/ec_trace_runner.py`; the devices are `tools/ec_reference.py`'s,
built on the reference model `tools/ant_component.py`.

```
python tools/ec_trace_runner.py            # every file here, both bindings
python tools/ec_trace_runner.py tire.json -v --binding ble
python tools/ec_trace_runner.py --fill     # capture every "hex": "?"
```

A scenario passes when every step meets its `expect` on every binding it
runs on, and (the acceptance criterion) both bindings end every command with
the same outcome and decode the same state page after every step.

| File | What it covers |
|---|---|
| `brake.json` | Devices 1-2; engagement sensor failing with the lever held; notice and severe fault; forward compatibility (a flag bit and field the receiver does not know) |
| `aero.json` | Devices 3-4; page 70 for one lost declaration entry; the lock, and across a power cycle; a restart with a procedure outstanding; asymmetric motion; supersession; a lost cancel; automatic mode with input records; a relayed measurement that goes quiet; its automation, or the rider at the element, moves it after a communication-loss fallback, and its automation after a battery one; no remote to lose, and one silent since before a power loss |
| `tire.json` | Devices 5-7; the order of checks; waiting for wheel speed and expiry; `STEP` after drift; `CANCEL` in Maintain; a pump that cools; sensor failure, stale reading, empty reservoir; duplicate and out-of-order commands; a preset over devices 6 and 7 that completes partially; a group member switched off |
| `fan.json` | Section 12.12: rounding up, no battery (no page 82), `STEP` at both ends, an override, stop after T, its automation, or the rider at the fan, starts it after such a stop, its last remote removed |
| `actuator.json` | Actuator Part 3: powered and passive droppers, suspension `STEP` with a repeated request sequence and the limit, a fork and shock group |
| `shifting.json` | Shifting section 11: devices 1-5 and the trials |
| `strength.json` | Strength 1.2 classes 1-7: the 4.6 schedule bounds at 120 attempts a minute, feature-gated detail pages, a hold |
| `section28.json` | Actuator section 28 (RadiANT only): a window that succeeds, two senders, a full table, a pending slot freed, the root set and its rotation on removal, page 1 X_AUTH verified, forged and wrong-root windows refused, the old root suspended |

## Schema

```json
{"spec": "docs/...", "section": "...", "scenarios": [
  {"name": "...", "covers": ["§6 ..."], "notes": "...",
   "device": "tire-reservoir",
   "devices": {"rear": "tire-wheel-pump",
               "front": {"ref": "tire-deflate-vent", "config": {"devnum": 4661},
                         "params": {"29.0": 3000}, "attrs": {}, "section28": {"x_auth": true},
                         "stationary": true}},
   "bindings": ["radiant", "ble"], "binding_specific": false,
   "steps": [{"do": "command", "as": "rider", "id": "up", "on": "rear",
              "bindings": ["radiant"], "fields": {...}, "expect": {...}}]}]}
```

- `device` (one device, named `dut`) or `devices` (named; a string is a
  reference name, `ref` or `kind` builds one, `config` overrides its
  configuration, `params` sets parameters: `"29.0"` is entry 0 of list
  parameter 29).
- Names in capitals (`OP_STEP`, `R_AT_LIMIT`, `SEM_FIRM`, `WINDOW_REMOTE`)
  are `ant_component` (then `ant_section28`) constants.
- `bindings` on a scenario or a step limits where it runs; a step skipped on
  a binding is left out of the cross-check. `binding_specific` turns the
  cross-check off for a scenario (no scenario uses it).
- `on` picks the device (default: the first); `as` the controller.

### Actions (`do`)

| Action | Fields |
|---|---|
| `pair` | `as`, `window`, `via` (`trace` = the scenario's binding, or `radiant`/`ble`), `route`, `role`, `key`, `identity`, `request` (send Request Control, default true) |
| `describe` | `as`, `lever` (`ec_reference.LEVERS`), or `side`/`controls`; `identity`; sends the Describe records and Request Control |
| `command` | `as`, `id`, `fields` (`"$slot:name"` is that controller's slot), `lost`, `deaf` (answer lost), `max_age_ms`, `age_ms` |
| `retransmit` | `as`, `id`: the same procedure again (same counter on RadiANT, same write on BLE) |
| `press`, `tap` | `as`, `control`, `action`, `press_id`, `age_10ms`, `lost`, `deaf`, `frame: "ri"` (page 35 on RadiANT); `tap` is pressed then released (`hold_ms`) |
| `resend_ri` | `as`, `id`: repeat a page 35 frame |
| `advance` | `ms`: time passes, every device ticks, every queue drains |
| `messages` | `count`, `grid`, `period_ms`: broadcast messages, heard by the observer |
| `request` | `page`, `d1`, `d2`: a public page 70 request |
| `local` | `call`, `args`, `kwargs`, `target`: a method of the component (its own sensor, a button, a fault) |
| `set` | `attrs`, `params` |
| `power_loss`, `switch` | `cause`; `off` (a switched-off device hears and sends nothing) |
| `ble_disconnect`, `ble_reconnect` | `as` |
| `ctl_set` | `as`, `counter`: a controller's next counter (a battery swap) |
| `hear_member`, `attach_member`, `link` | gear changer groups: `from`, `age_ms`; `member`, `index`; `name`, `attrs` (`deaf`) |
| `group` | `id`, `members` (`as`, `fields`): one command per configured member (section 2.11) |
| `decode` | `hex` with `gatt` (a characteristic name) or `page_kind` |
| `radiant_in` | `hex`: one frame to the component |
| `pair_window`, `xauth_listen`, `xauth_forge` | section 28: `pairers` (`name`, `seed`), `confirm`, `limit`; `name`, `root` (`component`, `pairer:<name>` or hex), `messages`, `slot_holder` |
| `strength_schedule` | `messages`, `attempt_every`, `set_size`, `rest_messages`, `details` |
| `check` | nothing: only `expect` |

### Levers (`describe` with `lever`)

The lever models the traces name, from `tools/ec_reference.py` `LEVERS`.
Control ids are those of the Describe records (actuator section 16.4);
the functions are the shifting section 3.4 values. Side is byte 2 bits 0-1
of record 0: 0 not stated, 1 left, 2 right.

| Lever | From | Side | Controls (id: function) |
|---|---|---|---|
| `lever-two-button` | shifting 11, device 1 | 2 right | 0: `0x10` harder; 1: `0x11` easier |
| `lever-one-button-left` | shifting 11, device 2 | 1 left | 0: `0x00` unassigned |
| `lever-one-button-right` | shifting 11, device 2 | 2 right | 0: `0x00` unassigned |
| `lever-one-button-none` | shifting 11, trial 1 | 0 not stated | 0: `0x00` unassigned |
| `lever-four-button` | shifting 11, trial 2 | 2 right | 0: `0x10` harder; 1: `0x11` easier; 2: `0x12` front harder; 3: `0x13` front easier |

A `press` or `tap` without `press_id` uses the next id of that control,
starting at 1.

### Expectations (`expect`)

| Key | Meaning |
|---|---|
| `result` | the step's command: `[state, reason or basis]` |
| `outcome` | `{id or "controller:id": [state, reason]}`, `null` for no answer |
| `seen` | the states a procedure went through |
| `no_answer` | the step's command got no answer |
| `state` | `{path: value}` on the component (`"dev:path"` for another; `a.b.0` walks attributes, keys and indexes) |
| `pages` | `[{page, sub, entry, on, fields, hex, absent}]`: what the component would send now |
| `heard` | `[{page, sub, fields, min, max, hex}]`: what the observer heard during the step |
| `gatt` | `[{char, fields, hex, none, any_binding}]`: `data`, `feature`, `adv` are read; `status`, `event`, `cp`, `racp`, `notify` are what the step notified (BLE only unless `any_binding`) |
| `events`, `no_events` | event codes logged (or not) during the step |
| `faults` | the fault list, in order |
| `counts` | `component.pair_counts` |
| `pairer`, `xauth`, `group`, `metrics`, `decoded`, `decoded_absent`, `returns` | section 28 pairers and receivers; a group's outcome (2.11); a schedule's measures; a `decode` step; a `local` call's return |
| `radiant`, `ble` | a nested `expect` that applies on that binding only |

A value may be a matcher: `{"min": a, "max": b}`, `{"approx": x, "tol": t}`,
`{"in": [...]}`, `{"not": v}`.

### The bytes

Every `hex` here was captured with `--fill` from a run whose logical
expectations (outcomes, fields, states) had already passed against the
specification text; from then on a change in any byte fails the trace.
`tools/check_ecomp_vectors.py` stays the single encoder: the runner checks
bytes produced by `tools/ant_component.py`, which that check holds to the
frozen vectors in the folder above.

### Readings the traces encode

Where the text left a choice, the scenario's `notes` say what the trace
encodes; the Phase 2b report lists them with their file and line.
