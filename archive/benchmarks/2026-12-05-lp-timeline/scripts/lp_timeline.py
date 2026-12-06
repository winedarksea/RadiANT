#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Per-slot HFXO/CONSTLAT timeline of a RADIANT_NRF_LOW_POWER master, and the
ESTIMATE saving of each Stream E candidate (archive/benchmarks/2026-12-05-lp-timeline).

No firmware, no hardware: the spans come from the constants in
radiant/src/radiant_radio_nrf.c, radiant_radio_nrf_lp.c and
radiant/include/radiant/radiant_transfer.h (cited per row), the per-us costs
from the datasheet rows tools/ant_power_est.py already uses, and the rates
from Gate G1 arm B (archive/benchmarks/2026-11-18-power-g1/).

    C:\\ncs\\toolchains\\dcbdc366a1\\opt\\bin\\python.exe -I \\
        archive/benchmarks/2026-12-05-lp-timeline/scripts/lp_timeline.py

Every current here is an ESTIMATE (typical datasheet rows x software proxies).
"""
from __future__ import annotations

import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.normpath(os.path.join(HERE, "..", "..", "..", "..", "tools")))
import ant_power_est as est  # noqa: E402  (the same Current rows the estimator prints)

# ---- Gate G1 arm B (B_est_counter, g1_summary.json) ----
SLOTS_PER_S = 4.060          # HFXO requests /s = TX ops /s
MEASURED_REQ_US = 4147       # hfxo_req_us / requests
TX_ON_US = 149               # radio_tx_us / TX ops
RX_ON_US = 640               # radio_rx_us / RX ops
CPU_PM_A, CPU_PM_B = 4.138, 4.853     # CPU active per-mille, A vs B
WAKES_A, WAKES_B = 25.35, 45.66       # idle entries /s, A vs B


def costs(hfxo_row: str) -> dict[str, float]:
    """uA per (1 us per slot) of each kind of time, at SLOTS_PER_S."""
    floor = est.L15_FLOOR.ma
    per = SLOTS_PER_S * 1e-6 * 1000.0          # duty per us/slot, then mA -> uA
    hf = est.L15_HFXO[hfxo_row]
    return {
        "constlat": (est.L15_CONSTLAT.ma - est.L15_IDLE0.ma) * per,
        "hfxo": (hf.ma - (floor if hf.total else 0.0)) * per,
        "rx": (est.L15_RX.ma - floor) * per,
        "cpu": (est.L15_CPU.ma - floor) * per,
    }


def timeline(a: argparse.Namespace) -> list[tuple[str, int, str]]:
    """Spans of one HFXO request, relative to the master frame's t_sync."""
    edge1_to_edge2 = a.startup + 100                      # LP_HFXO_LEAD_US
    edge2_to_from = a.arm_setup + a.edge2_isr             # LP_ARM_LEAD_US
    air_lead = 40 + 6 * 8                                 # air_lead_us(): ramp + preamble + 5 B address
    win_close = 2190 + a.late                             # api_post_master_rx(): SLOT_REPLY_US + guard
    return [
        ("EDGE 1 -> EDGE 2 (HFXO start-up allowance + ISR margin)", edge1_to_edge2,
         "LP_HFXO_LEAD_US = CONFIG_RADIANT_NRF_LP_HFXO_STARTUP_US + RADIANT_LP_HFXO_ISR_MARGIN_US"),
        ("EDGE 2 -> TX t_from", edge2_to_from, "LP_ARM_LEAD_US = ARM_SETUP_US + LP_EDGE2_ISR_US"),
        ("TX t_from -> t_sync (ramp, preamble, address)", air_lead, "air_lead_us()"),
        ("t_sync -> reply-window close", win_close,
         "RADIANT_TRANSFER_SLOT_REPLY_US + RADIANT_TRANSFER_ACK_GUARD_US"),
        ("window close -> RX terminal", 149, "close-compare tail + DISABLED ISR (radiant_radio_nrf.c caps comment)"),
        ("terminal -> release committed, release ISR", a.overhead, "fitted: measured total minus the rest"),
        ("release grace", a.grace, "LP_RELEASE_GRACE (lp_reconsider)"),
    ]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--startup", type=int, default=800)
    ap.add_argument("--arm-setup", type=int, default=80)
    ap.add_argument("--edge2-isr", type=int, default=150)
    ap.add_argument("--late", type=int, default=250, help="reply window late half-width")
    ap.add_argument("--grace", type=int, default=300)
    ap.add_argument("--overhead", type=int, default=40)
    ap.add_argument("--hfxo-row", default="ITIMER3", choices=sorted(est.L15_HFXO))
    a = ap.parse_args()

    c = costs(a.hfxo_row)
    spans = timeline(a)
    total = sum(s[1] for s in spans)
    print("ESTIMATE - datasheet rows x G1 proxies; nRF54L15 DK, direct LP build, 4 Hz bidirectional master")
    print(f"HFXO row {a.hfxo_row}\n")
    print(f"{'span':<58} {'us':>6}  source")
    for name, us, src in spans:
        print(f"{name:<58} {us:>6}  {src}")
    print(f"{'TOTAL (model)':<58} {total:>6}  measured {MEASURED_REQ_US} (G1 B, B2)\n")

    out_radio = total - TX_ON_US - RX_ON_US
    print("cost of one request per slot, uA:")
    print(f"  CONSTLAT     {total} us x {c['constlat']:.5f} = {total * c['constlat']:.2f}")
    print(f"  HFXO outside {out_radio} us x {c['hfxo']:.5f} = {out_radio * c['hfxo']:.2f}")
    one_way = total - (2190 + a.late + 149) + TX_ON_US + 20
    print(f"  one-way master (no reply window) would be ~{one_way} us: the simulator's ~1.7 ms")
    gap_cl = (total - one_way) * c["constlat"]
    gap_hf = (total - one_way - RX_ON_US) * c["hfxo"]
    print(f"  bidirectional excess {total - one_way} us = CONSTLAT {gap_cl:.2f} + HFXO {gap_hf:.2f}"
          f" = {gap_cl + gap_hf:.2f} uA\n")

    d_cpu_us = (CPU_PM_B - CPU_PM_A) * 1000.0            # us of CPU per second
    d_wakes = WAKES_B - WAKES_A
    per_wake_us = d_cpu_us / d_wakes
    print(f"LP CPU: +{d_cpu_us:.0f} us/s over {d_wakes:.2f} extra wakes/s"
          f" = {d_wakes / SLOTS_PER_S:.2f} per slot, {per_wake_us:.0f} us each (upper bound for a trivial ISR)")
    print(f"  one wake per slot = {per_wake_us * c['cpu']:.3f} uA\n")

    # (name, constlat us/slot saved, hfxo-outside us/slot saved, rx us/slot saved, wakes/slot added)
    tx_term = 120                      # TX terminal, us after t_sync (148 us frame end + ISR)
    rx_from = 2190 - 250 - 88          # RX t_from, us after t_sync
    gap = rx_from - tx_term
    cands = [
        ("H1 CONSTLAT on at the HFXO callback, not EDGE 1 (S4 p50 655 us)", 655, 0, 0, 0),
        (f"H2 CONSTLAT off in the TX->RX gap ({gap} us), back on 100 us early", gap - 100, 0, 0, 1),
        ("H1+H2", 655 + gap - 100, 0, 0, 1),
        ("C-B release lead 300 -> 108 us after an EMPTY turnaround", 192, 192, 0, 0),
        ("C-E window [1940,2440] -> [2070,2340] (early 120, late 150)", 100, -130, 230, 0),
        ("C-E' window +-150 about 2190 ([2040,2340])", 100, -100, 200, 0),
        ("C-C HFXO_STARTUP_US 800 -> 700", 100, 100, 0, 0),
        ("C-D LP_EDGE2_ISR_US 150 -> 100", 50, 50, 0, 0),
        ("C-F mask the unused XOSTARTED interrupt (1 wake/slot)", 0, 0, 0, -1),
    ]
    print(f"{'candidate':<64} {'CONSTLAT':>8} {'HFXO':>6} {'RX':>6} {'CPU':>6} {'total':>6}  uA saved")
    for name, cl, hf, rx, wk in cands:
        s_cl, s_hf, s_rx = cl * c["constlat"], hf * c["hfxo"], rx * c["rx"]
        s_cpu = -wk * per_wake_us * c["cpu"]
        print(f"{name:<64} {s_cl:>8.2f} {s_hf:>6.2f} {s_rx:>6.2f} {s_cpu:>6.2f} "
              f"{s_cl + s_hf + s_rx + s_cpu:>6.2f}")
    print("\nCPU column: one wake at the G1 average (an upper bound; a trivial ISR costs less).")
    print("C-E HFXO column is negative only because the estimator charges HFXO outside radio time.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
