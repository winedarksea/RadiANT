# SPDX-License-Identifier: Apache-2.0
#
# apps/scale/tests/wss - the WSS and BCS encoders, compiled unmodified as
# radiant/CMakeLists.txt compiles them into the scale's BLE image, and the
# scale's rule for when to advertise (apps/scale/src/scale_adv.h). The GATT
# glue (radiant_ble_wss.c) needs a Bluetooth host and is covered by the build
# row and the bench.
cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(scale_wss_test)

set(R ../../../../radiant)
target_sources(app PRIVATE
  src/test_wss.c
  src/test_adv.c
  ${R}/src/ble/radiant_ble_wss_encode.c
  ${R}/src/ble/radiant_ble_bcs_encode.c
)
target_include_directories(app PRIVATE ${R}/include ../../src)
