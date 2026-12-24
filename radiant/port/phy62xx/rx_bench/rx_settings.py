# SPDX-License-Identifier: Apache-2.0
"""The receive settings the PB-03F bench tries: ten, and no more after them.

Each names the public source that describes the register, what the backend
leaves there and the value to try. `rx_bench` refuses any register or bit
that rxb_core.h does not list. Two of the sources:

  THB2    github.com/pvvx/THB2, bthome_phy6222/SDK: the vendor's published
          lib/ble_controller/rf_phy_driver.c and
          components/ble/controller/rf_phy_driver.h
  PB-03   github.com/Ai-Thinker-AIoT/AiThinker-Open-BlueTooth-PB-03,
          components/profiles/phy_plus_phy/phy_plus_phy.c

Defaults are what those files write for BLE 1M. The console's `regs` prints
what the chip holds; strap_ab.py records it and drops a setting that would
change nothing.
"""
from __future__ import annotations

from dataclasses import dataclass


@dataclass(frozen=True)
class Setting:
    n: int                # the firmware's setting number
    name: str
    addr: int
    mask: int
    value: int
    default: int | None   # the same bits as the backend leaves them; None: not published
    source: str


SETTINGS = (
    Setting(1, "demod-60", 0x40030004, 0x00007F00, 0x00003C00, None,
            "PB-03, nRF24 mode: written with 'change to diff demod for nrf2.4G'. "
            "The backend uses that demodulator but leaves this field at reset"),
    Setting(2, "gain-max", 0x40030050, 0x0000001F, 0x00000010, 0x00000000,
            "THB2 rf_phy_driver.c, receive test: 'fix max gain'"),
    Setting(3, "agc-coded", 0x40030050, 0xFFFFFFFF, 0x22085580, 0x22086680,
            "THB2 rf_phy_driver.c: the AGC word for the other PHYs"),
    Setting(4, "agc-2m", 0x40030050, 0xFFFFFFFF, 0x22084580, 0x22086680,
            "THB2 rf_phy_driver.c: the AGC word for BLE 2M"),
    Setting(5, "sync-34", 0x40030000, 0xFF000000, 0x34000000, 0x3D000000,
            "THB2 rf_phy_driver.c: the sync threshold, 0x3d for BLE 1M and 0x42 or 0x98 "
            "for others. 0x34 is ours: on the 2026-12-17 bench 0x20 matched noise"),
    Setting(6, "offset+20k", 0x400300B4, 0x00FF0000, 0x00050000, 0x00000000,
            "THB2 rf_phy_driver.h RF_PHY_FREQ_FOFF_20KHZ, and PB-03's channel set: "
            "4 kHz a step"),
    Setting(7, "offset+40k", 0x400300B4, 0x00FF0000, 0x000A0000, 0x00000000,
            "the same, RF_PHY_FREQ_FOFF_40KHZ"),
    Setting(8, "offset+60k", 0x400300B4, 0x00FF0000, 0x000F0000, 0x00000000,
            "the same, RF_PHY_FREQ_FOFF_60KHZ"),
    Setting(9, "pga-narrow", 0x400300E0, 0x00000180, 0x00000080, 0x00000100,
            "THB2 rf_phy_driver.c: PGA bandwidth, 'small bw for zigbee and BLE2M'"),
    Setting(10, "filter-2m", 0x40030078, 0xFFC00000, 0xB2800000, 0xD3400000,
            "THB2 rf_phy_driver.c rf_rxDcoc_cfg(): the channel filter's other value"),
)
BY_N = {s.n: s for s in SETTINGS}
