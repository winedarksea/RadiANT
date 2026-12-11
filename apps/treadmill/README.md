# Treadmill reference design

Firmware for a treadmill to broadcast standard fitness profiles and accept
speed and incline commands, with your motor and deck driver behind one header.
The full guide is
[`docs/treadmill-reference-design.md`](../../docs/treadmill-reference-design.md).

## What the node speaks

| Radio | Profile | Who uses it |
|---|---|---|
| ANT+ | FE-C, equipment type 19 (treadmill), device type `0x11` | head units that read or control fitness equipment |
| ANT+ | Stride Based Speed and Distance (SDM), device type `0x7C` | watches and apps that only know foot pods, e.g. Zwift Run |
| BLE (`ble.conf`) | FTMS with Treadmill Data | phone and tablet apps |
| BLE (`ble.conf`) | Running Speed and Cadence (RSC) | apps that only know foot pods |
| ANT+ receive (`hr_rx.conf`, optional) | Heart rate, device type `0x78` | the runner's chest strap; the bpm goes out on FE-C page 16 and FTMS Treadmill Data |

Incline commands come from FE-C page 51 (the grade becomes the deck incline,
clamped to your range) and from FTMS Set Target Inclination (`0x03`). Speed
commands come from FTMS Set Target Speed (`0x02`). Both radios go through one
gate: a control-owner token, plus a motion rule that needs the safety key and
"remote control" enabled at the console before anything can start the belt or
tilt the deck remotely.

## Calories (`CONFIG_TREADMILL_FEC_METABOLIC`)

One switch turns on every calorie output: FE-C page 18, SDM page 3 and FTMS
Expended Energy. On BLE the record then goes out in two notifications at the
default MTU (FTMS §4.19). The figure is an **estimate** from belt speed, grade
and what is known about the user (`src/treadmill_energy.c`):
LCDA graded walking, the Height-Weight-Speed model when the user's height is
known, RE3 graded running, and Mifflin-St Jeor resting rate when height, age
and sex are known. The default is gross; `CONFIG_TREADMILL_ENERGY_NET` reports
net. Even the best equations miss an individual by about 5-12 %. Mass comes
from FE-C page 55 or the source (75 kg if neither); height, age and sex from
`treadmill_source_report_user_profile()`. A console that computes its own
figure reports it with `treadmill_source_report_energy_rate()` and that is
published instead.

### How the estimate is made

ACSM, the previous model, is a single line for walking and one for running,
cannot model downhill, and on RE3's data misses level running by 15.6 % RMSD
against 9.2 % for RE3. The current models, with page and equation references
in `tools/gen_treadmill_energy.py`:

- **Walking:** LCDA graded walking (Looney et al. 2019, MSSE 51:1954, Eq. 2).
- **Walking, height known:** the Height-Weight-Speed model (Weyand et al.
  2013, J Appl Physiol 115:1332) on the flat plus LCDA's grade term, which is
  zero at 0 %. HWS is blended linearly into LCDA's level term between 1.6 and
  1.9 m/s, the top of its data; alone it would put a ~36 % step at the
  walk-run switch. The blend is this project's choice, not from a paper.
- **Running:** RE3 graded running (Looney, Hoogkamer & Kram 2025, Eq. 4 with
  the erratum's "+ 43").
- **Resting:** Mifflin-St Jeor when height, age and sex are known. Ages above
  120 count as unknown, and the result is floored at half the default resting
  rate, so an extreme profile cannot report a resting rate near zero.
- **Gait:** chosen by speed with hysteresis (run at 2100 mm/s, walk again
  below 1900 mm/s, both Kconfig), or by the source
  (`treadmill_source_report_gait()`).

LCDA's 1.44 W/kg constant is a standing rate, and RE3 treats it the same way.
Ludlow & Weyand 2017 put standing at 1.4x supine rest, so a known resting rate
R replaces 1.44 W/kg x mass with 1.4 x R, and the default resting rate is
1.44 / 1.4 = 1.03 W/kg. Net is gross minus resting; gross never falls below
resting.

The code is integer only and calls no kernel, so a console MCU can take
`src/treadmill_energy.c` as it is. The exponential grade terms are generated
1-D tables (~0.5 KB; `python tools/gen_treadmill_energy.py`, checked in CI
with `--check`). The ANT+ wire does not change: page 18 already carries a rate
and a total, FE-C's page rotation is untouched, and METs stay unreported.

Known limits: Weyand et al. 2021 (J Appl Physiol 131:1272, n = 7, overground)
found LCDA over-predicting free walking by about 20 %. That study is small, was
run by the authors of a competing equation, and LCDA was fitted to treadmill
data, which is this product's case, so LCDA stays. Tests:
`tools/test_gen_treadmill_energy.py` (the papers' check values, table error
under 1 %) and `tests/energy`.

## Where to start

1. Copy `src/treadmill_source_custom.c` and fill in your driver. Read
   `src/treadmill_source.h` first, and `src/treadmill_sim.c` as the worked
   example.
2. Build with `-Dtreadmill_EXTRA_CONF_FILE="dual.conf;product.conf"` (copy
   `product.conf.example` and set your identity). The prefix must be
   `treadmill_`, or the fragments are dropped without an error.
3. Set your machine's speed and incline range (`CONFIG_TREADMILL_MAX_SPEED_CENTI_KPH`,
   `CONFIG_TREADMILL_MIN_INCLINE_DECI`, `CONFIG_TREADMILL_MAX_INCLINE_DECI`)
   and the steps apps offer (`CONFIG_TREADMILL_INCLINE_STEP_DECI`,
   `CONFIG_TREADMILL_SPEED_STEP_CENTI_KPH`).
4. Work through the production checklist (guide §6).

## This is not the bike trainer

`apps/smart_trainer` is the reference design for a controllable bike trainer,
and `apps/trainer` is an FE-C simulator for bench work. They share module code
with this app (the FTMS service, the FE-C master, the control arbiter) but no
app code. A trainer turns power, resistance and road grade into brake force,
and has no motion rule. A treadmill moves a belt and a deck that carry a
person. The guide's §1a has a side-by-side table.
