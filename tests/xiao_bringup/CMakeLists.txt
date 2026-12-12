# SPDX-License-Identifier: Apache-2.0
#
# Bring-up check for the Seeed XIAO nRF54LM20A board definition in
# boards/seeed/xiao_nrf54lm20a: console on the SAMD11 COM port, the three
# LEDs, the button and the LFXO. Not a twister suite (no testcase.yaml):
# it needs the board and someone watching the LEDs.
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(xiao_bringup)
target_sources(app PRIVATE src/main.c)
