# Seeed XIAO nRF54LM20A (backported board)

This is Zephyr's `xiao_nrf54lm20a` board, backported because NCS v3.4.0's
Zephyr predates it. Delete this directory once the NCS release in use ships
the board.

- **Source:** Zephyr `main`, commit `1bb704fee7298612c990eba0f4599d076066a8ea`,
  `boards/seeed/xiao_nrf54lm20a/` plus the shared `openocd_nrf54l.cfg` it
  sources.
- **Licence:** Apache-2.0, the same as this project. See
  [docs/third-party.md](../../../docs/third-party.md) and `NOTICE`.
- **Use:** pass `-DBOARD_ROOT=<repo>` and `-b xiao_nrf54lm20a/nrf54lm20a/cpuapp`.
  `scripts/build_all.ps1` rows set `board_root=$true` to do this.

## Unchanged files

`seeed_xiao_connector.dtsi`, `xiao_nrf54lm20a_nrf54lm20a-pinctrl.dtsi`,
`pre_dt_board.cmake`, `support/openocd_nrf54l.cfg`.

## Changed files

| File | Change |
|---|---|
| `board.yml` | cpuapp only. The upstream non-secure (`ns`) variant and the `runners` block are dropped. |
| `Kconfig.xiao_nrf54lm20a` | cpuapp only. |
| `Kconfig.defconfig` | Only `HW_STACK_PROTECTION`. Upstream turns on `SENSOR` and `REGULATOR` for the nPM1300 and IMU, which this tree leaves disabled. |
| `board.cmake` | openocd and jlink runners only, with a pointer to `scripts/flash_xiao.py`. |
| `..._cpuapp_defconfig`, `..._cpuapp.yaml` | NCS v3.4.0's nRF54LM20 DK lines (`NRF_GRTC_START_SYSCOUNTER`, no null-pointer detection). |
| `..._cpuapp.dts` | Uses NCS's `nrf54lm20a_cpuapp_partition.dtsi`. |
| `..._cpuapp_common.dtsi` | Upstream's two common files merged into one, then the changes below. |
| `support/openocd.cfg` | Sources `openocd_nrf54l.cfg` from beside itself. |

The common devicetree differs from upstream in these ways:

- There is no `zephyr,bt-hci` chosen node, because NCS uses `bt_hci_sdc`.
- There are no `xo24m` or `lfclk` nodes, because the NCS SoC dtsi supplies them.
- `usbhs` and `vregusb` are not enabled. The SoC's USB is not wired: the USB-C
  port belongs to a SAMD11 debugger and CDC bridge.
- The IMU on `i2c30` and its ADC channels are removed.
- The nPM1300 PMIC bus and every child node are `status = "disabled"`. A child
  with no `status` counts as enabled even on a disabled bus, and the MFD driver
  then fails to link.
- The SPI NOR `py25q64` is disabled by default. It runs at 8 MHz, with
  `use-fast-read` and `requires-ulbpr`. The Matter release overlay enables it
  for the MCUboot secondary slot.
- `pwmleds` is on `pwm20` with a 20 ms period: OUT0 is red on P1.22, OUT1 is
  blue on P1.23 and OUT2 is green on P1.24. All are active low.
- Aliases: `led0` (blue), `sw0` (P0.09), `mcuboot-button0`, `mcuboot-led0` and
  `watchdog0`.
- `uart20` runs at 115200 on TX P1.11 and RX P1.10, which reach the SAMD11's
  CDC bridge. `uart21` is on the header pins P1.08 and P1.09.

## Flashing and the debugger

The NCS toolchain has no OpenOCD, so use `scripts/flash_xiao.py`
(`info`, `read`, `flash`, `recover`, `reset`). It drives the SAMD11's
CMSIS-DAP interface through pyOCD. The factory demo is APPROTECT-locked, so
run `recover` once on a new board. The CDC port sends nothing until the host
asserts DTR. More detail is in
[docs/gotchas.md](../../../docs/gotchas.md#xiao-nrf54lm20a).
