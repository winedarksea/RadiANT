#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate the treadmill energy-estimate tables and their ztest vectors.

    C:\\ncs\\toolchains\\dcbdc366a1\\opt\\bin\\python.exe tools\\gen_treadmill_energy.py
    C:\\ncs\\toolchains\\dcbdc366a1\\opt\\bin\\python.exe tools\\gen_treadmill_energy.py --check

Outputs (both committed):

    apps/treadmill/src/treadmill_energy_tables.h     integer tables + constants
    apps/treadmill/tests/energy/src/energy_vectors.h float-reference vectors

The float functions below are the REFERENCE: apps/treadmill/src/
treadmill_energy.c is the same arithmetic in integers, and the vectors check
the C against these functions at points that are deliberately off the table
grid. tools/test_gen_treadmill_energy.py checks these functions against the
papers' own worked values, and the tables against these functions.

``--check`` renders into memory and diffs against the files on disk, ignoring
CR/LF differences (a Windows checkout with autocrlf must not read as drift).

THE MODELS, each transcribed from the paper named (page and equation numbers
are the published version's unless marked preprint). Units: metabolic rate in
W/kg, speed S in m/s.

  Walking, LCDA graded walking equation. Looney DP, Santee WR, Hansen EO,
  Bonventre PJ, Chalmers CR, Potter AW. Estimating energy expenditure during
  level, uphill, and downhill walking. Med Sci Sports Exerc 2019;51(9):
  1954-1960, doi 10.1249/MSS.0000000000002002. Eq. 2 (p. 1955) with the
  coefficients of Table 2 (p. 1956):

      EE = 1.44 + 1.94*S^0.43 + 0.24*S^4 + 0.34*S*G*(1 - 1.05^(1 - 1.1^(G + 32)))

  G is percent grade (100 * rise/run). 1.44 is the standing term (p. 1955:
  "The LCDA walking equation includes a constant to account for standing EE
  (1.44)"). Grades in the data: -40 % to 45 % (abstract); speeds 0 to
  1.96 m/s (Table 1).

  Walking with the user's height known: the Height-Weight-Speed model.
  Weyand PG, Smith BR, Schultz NS, Ludlow LW, Puyau MR, Butte NF. Predicting
  metabolic rate across walking speed: one fit for all body sizes? J Appl
  Physiol 2013;115:1332-1342, doi 10.1152/japplphysiol.01333.2012. Eq. 2
  (p. 1341), the authors' simplified form for general prediction:

      VO2gross = 2.0 * VO2rest + 5.6 * V^2 / Ht     (ml O2/kg/min, V m/s, Ht m)

  converted at 20.1 J/ml O2, the energetic equivalent the same paper uses
  (Methods, p. 1334). It is a LEVEL model; on a grade the LCDA grade term
  above is added, which is zero at 0 % grade, so the composite equals HWS
  exactly on the flat. The protocol's speeds were 0.4 to 1.9 m/s, and above
  ~1.6 m/s the simplified quadratic falls well below LCDA's quartic (at
  2.1 m/s, 1.75 m: 6.8 vs 8.8 W/kg), which would put a ~36 % step at the
  walk-run switch. So the level term blends linearly from HWS at 1.6 m/s to
  LCDA's level term at 1.9 m/s and is LCDA's above. The composite and the
  blend are this project's, not a paper's. Heights outside 1.0-2.5 m are
  treated as unknown.

  Running, RE3 graded running equation. Looney DP, Hoogkamer W, Kram R.
  Metabolic energy expenditure during level, uphill, and downhill running.
  Eur J Appl Physiol 2025, doi 10.1007/s00421-025-05999-5; preprint bioRxiv
  10.1101/2025.06.05.658094 v1, Eq. 4 (preprint p. 10), with the
  published erratum that restores the "+ 43" the article first omitted:

      M = 4.43 + 1.51*S + 0.37*S^2 + 30.43*S*G*(1 - 1.133^(1 - 1.056^(100*G + 43)))

  G is DECIMAL grade here (rise/run), unlike LCDA. Grades in the data: -0.45
  to 0.82 (preprint p. 11). The paper treats 1.44 W/kg (LCDA's standing term)
  as the standing rate inside this gross figure (preprint p. 9 and Fig. 1).
  Check value: the preprint's vertical-km example (S = 1.11 m/s, G = 0.52)
  is 24.13 W/kg from Eq. 4. The preprint's text (p. 11) prints 25.51 for
  RE3 and 24.13 for HTK; Eq. 5 (HTK) gives 25.51, so the text has the two
  labels swapped. tools/test_gen_treadmill_energy.py pins both.

  Resting rate with age, sex and height known: Mifflin-St Jeor. Mifflin MD,
  St Jeor ST, Hill LA, Scott BJ, Daugherty SA, Koh YO. A new predictive
  equation for resting energy expenditure in healthy individuals. Am J Clin
  Nutr 1990;51:241-247. The abstract gives the combined fit:
      REE = 9.99*W + 6.25*H - 4.92*A + 166*sex - 161     (kcal/day; sex 1 male)
  and reports that simplifying it per sex did not change its predictive
  value. The simplified form used here (secondary sources, not the
  primary text):
      men:   10*W + 6.25*H - 5*A + 5
      women: 10*W + 6.25*H - 5*A - 161
  W kg, H cm, A years.

  Standing vs resting. Ludlow LW, Weyand PG. Walking economy is predictably
  determined by speed, grade, and gravitational load. J Appl Physiol 2017;
  123:1288-1302, Results (p. 1291): the standing rate averaged over 12
  walking-literature sources (4.5 ml/kg/min, Table 3) "was 1.4 times greater
  than the mean supine resting metabolic rate". LCDA's 1.44 W/kg standing
  constant was fitted to that same kind of literature-aggregated data, so
  1.4 is the factor that turns a resting rate into a standing rate in the
  LCDA/RE3 sense, and 1.44 / 1.4 is the default resting rate (1.03 W/kg; the
  same paper measured 3.13 ml/kg/min = 1.05 W/kg supine). The same paper
  found sitting and supine rates equal, so a seated REE equation (Mifflin)
  stands in for the supine rate.

Dependencies: the standard library only.
"""

from __future__ import annotations

import argparse
import difflib
import math
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TABLES_PATH = ROOT / "apps" / "treadmill" / "src" / "treadmill_energy_tables.h"
VECTORS_PATH = ROOT / "apps" / "treadmill" / "tests" / "energy" / "src" / "energy_vectors.h"

# ── Model constants (see the docstring for sources) ─────────────────────────

STAND_W_KG = 1.44            # LCDA standing term; RE3's standing rate
STAND_PER_REST = 1.4         # Ludlow & Weyand 2017
J_PER_ML_O2 = 20.1           # Weyand et al. 2013
HWS_REST_MULT = 2.0          # Weyand et al. 2013, Eq. 2
HWS_SPEED_COEF = 5.6         # ml O2/kg/min per (m/s)^2/m
HWS_BLEND_FROM_MM_S = 1600   # HWS alone up to here ...
HWS_BLEND_TO_MM_S = 1900     # ... LCDA's level term alone from here
HEIGHT_MIN_MM, HEIGHT_MAX_MM = 1000, 2500
# Ages above this are treated as unknown: Mifflin's -5 A term would take the
# resting rate towards zero.
AGE_MAX_Y = 120
# Mifflin is floored at this fraction of the default resting rate, so an
# extreme profile cannot report a resting rate near zero.
REST_FLOOR_FRACTION = 0.5

# ── Grids ───────────────────────────────────────────────────────────────────
# Walking level term: 0..3.0 m/s in 0.05 m/s. Above 3 m/s nobody walks; a
# forced walking gait is clamped there. The S^0.43 term is steep near zero:
# the fine step keeps the interpolation inside 1 % from 0.2 m/s up.
WALK_SPEED_STEP_MM_S = 50
WALK_SPEED_MAX_MM_S = 3000
# Grade tables, centi-percent, in 1 % steps over each model's data span (RE3
# is clamped at +45 %: its data reach +82 %, no treadmill does).
GRADE_STEP_CENTI = 100
WALK_GRADE_MIN_CENTI, WALK_GRADE_MAX_CENTI = -4000, 4500
RUN_GRADE_MIN_CENTI, RUN_GRADE_MAX_CENTI = -4500, 4500
RUN_SPEED_MAX_MM_S = 6500


# ── Float reference models ──────────────────────────────────────────────────

def lcda_level(s: float) -> float:
    """LCDA level walking, W/kg, standing included (Looney 2019, Eq. 1/2)."""
    return 1.44 + 1.94 * s ** 0.43 + 0.24 * s ** 4


def lcda_grade_slope(g_pct: float) -> float:
    """LCDA grade term divided by S: W/kg per m/s, G in percent."""
    return 0.34 * g_pct * (1.0 - 1.05 ** (1.0 - 1.1 ** (g_pct + 32.0)))


def re3_level(s: float) -> float:
    """RE3 level running, W/kg (Looney, Hoogkamer & Kram 2025, Eq. 1)."""
    return 4.43 + 1.51 * s + 0.37 * s * s


def re3_grade_slope(g_pct: float) -> float:
    """RE3 grade term divided by S: W/kg per m/s. Eq. 4 takes decimal grade."""
    g = g_pct / 100.0
    return 30.43 * g * (1.0 - 1.133 ** (1.0 - 1.056 ** (100.0 * g + 43.0)))


def hws_speed_term(s: float, ht_m: float) -> float:
    """HWS speed-dependent term, W/kg (Weyand 2013 Eq. 2, at 20.1 J/ml)."""
    return HWS_SPEED_COEF * s * s / ht_m * J_PER_ML_O2 / 60.0


def mifflin_w(mass_kg: float, height_cm: float, age_y: float, male: bool) -> float:
    """Mifflin-St Jeor REE in W (kcal/day * 4184 J / 86400 s)."""
    kcal_day = 10.0 * mass_kg + 6.25 * height_cm - 5.0 * age_y + (5.0 if male else -161.0)
    return kcal_day * 4184.0 / 86400.0


def clamp(x, lo, hi):
    return lo if x < lo else hi if x > hi else x


def estimate_mw(speed_mm_s, grade_centi, gait, mass_kg, height_mm=0, age_y=0, sex=0):
    """The whole estimator in floats, as treadmill_energy.c defines it.

    gait: "walk" or "run" (the vectors fix the gait; hysteresis is tested in
    C). Returns (gross_mw, resting_mw). sex: 0 unknown, 1 male, 2 female.
    """
    if not HEIGHT_MIN_MM <= height_mm <= HEIGHT_MAX_MM:
        height_mm = 0
    complete = height_mm > 0 and 0 < age_y <= AGE_MAX_Y and sex in (1, 2)
    if complete:
        resting = max(mifflin_w(mass_kg, height_mm / 10.0, age_y, sex == 1),
                      mass_kg * STAND_W_KG / STAND_PER_REST * REST_FLOOR_FRACTION)
        standing = resting * STAND_PER_REST
    else:
        resting = mass_kg * STAND_W_KG / STAND_PER_REST
        standing = mass_kg * STAND_W_KG
    if speed_mm_s == 0:
        gross = standing
    elif gait == "walk":
        s = min(speed_mm_s, WALK_SPEED_MAX_MM_S) / 1000.0
        g = clamp(grade_centi, WALK_GRADE_MIN_CENTI, WALK_GRADE_MAX_CENTI) / 100.0
        lcda = standing + mass_kg * (lcda_level(s) - STAND_W_KG)
        if height_mm > 0:
            hws = HWS_REST_MULT * resting + mass_kg * hws_speed_term(s, height_mm / 1000.0)
            w = clamp((speed_mm_s - HWS_BLEND_FROM_MM_S)
                      / (HWS_BLEND_TO_MM_S - HWS_BLEND_FROM_MM_S), 0.0, 1.0)
            level = hws + (lcda - hws) * w
        else:
            level = lcda
        gross = level + mass_kg * s * lcda_grade_slope(g)
    else:
        s = min(speed_mm_s, RUN_SPEED_MAX_MM_S) / 1000.0
        g = clamp(grade_centi, RUN_GRADE_MIN_CENTI, RUN_GRADE_MAX_CENTI) / 100.0
        gross = standing + mass_kg * (re3_level(s) - STAND_W_KG + s * re3_grade_slope(g))
    gross = max(gross, resting)
    return gross * 1000.0, resting * 1000.0


# ── Tables ──────────────────────────────────────────────────────────────────

def walk_level_table():
    return [round(lcda_level(v / 1000.0) * 1000.0)
            for v in range(0, WALK_SPEED_MAX_MM_S + 1, WALK_SPEED_STEP_MM_S)]


def grade_table(fn, lo, hi):
    return [round(fn(c / 100.0) * 1000.0) for c in range(lo, hi + 1, GRADE_STEP_CENTI)]


def c_array(ctype, name, values, per_line=10):
    lines = ["static const %s %s[%d] = {" % (ctype, name, len(values))]
    for i in range(0, len(values), per_line):
        lines.append("\t" + ", ".join(str(v) for v in values[i:i + per_line]) + ",")
    lines.append("};")
    return "\n".join(lines)


HEADER = """/* SPDX-License-Identifier: Apache-2.0 */
/*
 * GENERATED by tools/gen_treadmill_energy.py - do not edit. Regenerate with
 * that script; CI runs it with --check. The models, their papers and the
 * equation numbers are in the script's docstring and in treadmill_energy.c.
 *
 * Units: mW per kg of body mass (the papers' W/kg x 1000). Grade tables are
 * the grade term divided by speed, mW/kg per m/s, so the term is
 * table(grade) x speed_mm_s / 1000.
 *
 * Included by treadmill_energy.c only.
 */
"""


def render_tables() -> str:
    wl = walk_level_table()
    wg = grade_table(lcda_grade_slope, WALK_GRADE_MIN_CENTI, WALK_GRADE_MAX_CENTI)
    rg = grade_table(re3_grade_slope, RUN_GRADE_MIN_CENTI, RUN_GRADE_MAX_CENTI)
    assert max(wl) < 65536 and min(wl) >= 0
    assert all(-32768 <= v < 32768 for v in wg + rg)
    out = [HEADER,
           "#ifndef TREADMILL_ENERGY_TABLES_H_",
           "#define TREADMILL_ENERGY_TABLES_H_",
           "",
           "#include <stdint.h>",
           "",
           "/* LCDA standing term and RE3's standing rate, mW/kg (Looney 2019). */",
           "#define TE_STAND_MW_KG %d" % round(STAND_W_KG * 1000),
           "/* Standing / resting, x1000 (Ludlow & Weyand 2017). */",
           "#define TE_STAND_PER_REST_X1000 %d" % round(STAND_PER_REST * 1000),
           "/* Default resting rate, mW/kg: the standing term / 1.4. */",
           "#define TE_REST_DEFAULT_MW_KG %d" % round(STAND_W_KG * 1000 / STAND_PER_REST),
           "/* HWS (Weyand 2013 Eq. 2): resting multiple, and the speed term",
           " * 5.6 ml/kg/min x 20.1 J/ml / 60 s in mW/kg per (mm/s)^2 / mm,",
           " * as NUM / DEN. */",
           "#define TE_HWS_REST_MULT %d" % round(HWS_REST_MULT),
           "#define TE_HWS_NUM %d" % round(HWS_SPEED_COEF * J_PER_ML_O2 * 100),
           "#define TE_HWS_DEN %d" % (60 * 100),
           "/* HWS alone up to FROM, LCDA's level term alone from TO, linear between. */",
           "#define TE_HWS_BLEND_FROM_MM_S %d" % HWS_BLEND_FROM_MM_S,
           "#define TE_HWS_BLEND_TO_MM_S %d" % HWS_BLEND_TO_MM_S,
           "/* Heights outside this span are treated as unknown, mm. */",
           "#define TE_HEIGHT_MIN_MM %d" % HEIGHT_MIN_MM,
           "#define TE_HEIGHT_MAX_MM %d" % HEIGHT_MAX_MM,
           "/* Ages above this are treated as unknown, years. */",
           "#define TE_AGE_MAX_Y %d" % AGE_MAX_Y,
           "/* Mifflin's floor, per mille of the default resting rate. */",
           "#define TE_REST_FLOOR_X1000 %d" % round(REST_FLOOR_FRACTION * 1000),
           "/* RE3 level (Looney 2025 Eq. 1): 4.43 + 1.51 S + 0.37 S^2, mW/kg. */",
           "#define TE_RE3_C0 4430",
           "#define TE_RE3_C1 1510",
           "#define TE_RE3_C2 370",
           "",
           "#define TE_WALK_SPEED_STEP_MM_S %d" % WALK_SPEED_STEP_MM_S,
           "#define TE_WALK_SPEED_MAX_MM_S %d" % WALK_SPEED_MAX_MM_S,
           "#define TE_RUN_SPEED_MAX_MM_S %d" % RUN_SPEED_MAX_MM_S,
           "#define TE_GRADE_STEP_CENTI %d" % GRADE_STEP_CENTI,
           "#define TE_WALK_GRADE_MIN_CENTI (%d)" % WALK_GRADE_MIN_CENTI,
           "#define TE_WALK_GRADE_MAX_CENTI %d" % WALK_GRADE_MAX_CENTI,
           "#define TE_RUN_GRADE_MIN_CENTI (%d)" % RUN_GRADE_MIN_CENTI,
           "#define TE_RUN_GRADE_MAX_CENTI %d" % RUN_GRADE_MAX_CENTI,
           "",
           "/* LCDA level walking incl. standing, at 0, 50, ... 3000 mm/s. */",
           c_array("uint16_t", "te_walk_level_mw_kg", wl),
           "",
           "/* LCDA grade term / S, at -40.00 % .. +45.00 % in 1 % steps. */",
           c_array("int16_t", "te_walk_grade_mw_kg_per_m_s", wg),
           "",
           "/* RE3 grade term / S, at -45.00 % .. +45.00 % in 1 % steps. */",
           c_array("int16_t", "te_run_grade_mw_kg_per_m_s", rg),
           "",
           "#endif /* TREADMILL_ENERGY_TABLES_H_ */",
           ""]
    return "\n".join(out)


# ── Vectors ─────────────────────────────────────────────────────────────────
# Off-grid on purpose: speeds not on the 50 mm/s grid, grades not on whole
# percent, masses not 75 kg. (speed_mm_s, grade_centi, gait, mass_10g,
# height_mm, age_y, sex)

VECTOR_POINTS = [
    (1337, 0, "walk", 7500, 0, 0, 0),
    (1337, 733, "walk", 8210, 0, 0, 0),
    (1111, -1270, "walk", 6340, 0, 0, 0),
    (523, 2417, "walk", 9050, 0, 0, 0),
    (1789, -3333, "walk", 7020, 0, 0, 0),
    (1960, 4450, "walk", 7500, 0, 0, 0),
    (2777, 0, "run", 7500, 0, 0, 0),
    (3333, 150, "run", 6880, 0, 0, 0),
    (4167, -850, "run", 8030, 0, 0, 0),
    (2235, 1210, "run", 7500, 0, 0, 0),
    (5555, -2875, "run", 6450, 0, 0, 0),
    (1110, 4450, "run", 7700, 0, 0, 0),
    # height known: HWS composite, default resting rate
    (1337, 0, "walk", 7500, 1780, 0, 0),
    (1213, 625, "walk", 6000, 1625, 0, 0),
    (1777, 0, "walk", 7500, 1750, 0, 0),      # inside the blend
    (2050, 410, "walk", 7500, 1750, 0, 0),    # above it: LCDA level
    (1337, 0, "walk", 7500, 600, 0, 0),       # implausible height: ignored
    # full profile: Mifflin resting, HWS walking / swapped standing running
    (1337, 0, "walk", 8000, 1800, 35, 1),
    (987, -470, "walk", 6100, 1650, 52, 2),
    (3010, 310, "run", 7100, 1720, 28, 2),
    (3890, 0, "run", 8800, 1880, 41, 1),
    # stopped belt: the standing rate, both gaits
    (0, 0, "walk", 7500, 0, 0, 0),
    (0, 300, "run", 8000, 1800, 35, 1),
    # clamps: beyond the walking table, beyond the grade spans
    (3600, 0, "walk", 7500, 0, 0, 0),
    (2500, 6000, "walk", 7500, 0, 0, 0),
    (7000, -6000, "run", 7500, 0, 0, 0),
]


def render_vectors() -> str:
    lines = ["/* SPDX-License-Identifier: Apache-2.0 */",
             "/*",
             " * GENERATED by tools/gen_treadmill_energy.py - do not edit.",
             " * Float-reference values at off-grid points; the C estimator must",
             " * land within the suite's tolerance of every one.",
             " */",
             "#ifndef ENERGY_VECTORS_H_",
             "#define ENERGY_VECTORS_H_",
             "",
             "#include <stdint.h>",
             "",
             "struct energy_vector {",
             "\tuint32_t speed_mm_s;",
             "\tint32_t grade_centi_pct;",
             "\tuint8_t gait; /* TREADMILL_GAIT_WALK / _RUN */",
             "\tuint16_t mass_10g;",
             "\tuint16_t height_mm;",
             "\tuint8_t age_y;",
             "\tuint8_t sex;",
             "\tuint32_t gross_mw;",
             "\tuint32_t resting_mw;",
             "};",
             "",
             "static const struct energy_vector energy_vectors[] = {"]
    for (v, g, gait, m10, h, a, sex) in VECTOR_POINTS:
        gross, rest = estimate_mw(v, g, gait, m10 / 100.0, h, a, sex)
        lines.append("\t{ %d, %d, %s, %d, %d, %d, %d, %d, %d }," % (
            v, g, "TREADMILL_GAIT_WALK" if gait == "walk" else "TREADMILL_GAIT_RUN",
            m10, h, a, sex, round(gross), round(rest)))
    lines += ["};", "", "#endif /* ENERGY_VECTORS_H_ */", ""]
    return "\n".join(lines)


def normalize(text: str) -> str:
    return text.replace("\r\n", "\n")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--check", action="store_true",
                        help="render into memory, diff against the files, exit 1 on drift")
    args = parser.parse_args()
    wanted = {TABLES_PATH: render_tables(), VECTORS_PATH: render_vectors()}
    if args.check:
        drift = False
        for path, text in wanted.items():
            have = normalize(path.read_text(encoding="utf-8")) if path.exists() else ""
            if have != text:
                drift = True
                sys.stdout.writelines(difflib.unified_diff(
                    have.splitlines(True), text.splitlines(True),
                    fromfile=str(path.relative_to(ROOT)), tofile="generated"))
        if drift:
            print("treadmill energy tables drifted: rerun tools/gen_treadmill_energy.py")
            return 1
        return 0
    for path, text in wanted.items():
        path.parent.mkdir(parents=True, exist_ok=True)
        with open(path, "w", encoding="utf-8", newline="") as handle:
            handle.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
