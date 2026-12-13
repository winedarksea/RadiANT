# Copyright (c) 2025 Seeed Technology Co., Ltd.
# SPDX-License-Identifier: Apache-2.0
#
# Backported from upstream Zephyr; see README.md. This repository flashes the
# board with scripts/flash_xiao.ps1 (pyOCD over the on-board SAMD11
# CMSIS-DAP), because the NCS v3.4.3 toolchain bundle ships no OpenOCD. The
# OpenOCD runner is kept for anyone who has an OpenOCD that knows the part.

if(CONFIG_SOC_NRF54LM20A_CPUAPP)
  board_runner_args(openocd "--cmd-load=nrf54l_load" "--cmd-erase=nrf54l_mass_erase"
                    "--cmd-verify=verify_image" -c "targets nrf54lm20a.cpu")
  board_runner_args(jlink "--device=nRF54LM20A_M33" "--speed=4000")
endif()

include(${ZEPHYR_BASE}/boards/common/openocd.board.cmake)
include(${ZEPHYR_BASE}/boards/common/jlink.board.cmake)
