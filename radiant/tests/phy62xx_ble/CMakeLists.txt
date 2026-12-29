# SPDX-License-Identifier: Apache-2.0
#
# The PHY62xx's Bluetooth link (port/phy62xx/ble/ble_link.c) over a radio played by
# the test, with the real ble_conn.c and ble_att.c; and ble_radio.h's times. What
# the chip's radio does with them only a bench can tell.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_phy62xx_ble_tests)

target_sources(app PRIVATE src/main.c ../../port/phy62xx/ble/ble_link.c
  ../../port/ble/ble_att.c ../../port/ble/ble_conn.c)
# port/phy62xx/ble has its ble_chip.h.
target_include_directories(app PRIVATE ../../port/phy62xx/ble ../../port/phy62xx
  ../../port/ble ../../port/app ../../include)
# radiant_port.h. After every other directory: the same one holds the bare-metal
# build's stand-ins for Zephyr's headers.
target_compile_options(app PRIVATE
  -idirafter ${CMAKE_CURRENT_SOURCE_DIR}/../../port/baremetal/include)
