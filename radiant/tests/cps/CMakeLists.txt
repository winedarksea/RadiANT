# SPDX-License-Identifier: Apache-2.0
#
# radiant/tests/cps - the Cycling Power Service's pure halves and the power
# publisher on native_sim, with no radio and no Bluetooth host: the
# Measurement encoder, the Control Point decision table (over
# radiant_ble_sc's CPS dialect), and radiant_sensor_power driving the real
# ANT+ Bicycle Power master and the CPS snapshot from the same reports,
# with the one calibration seam both radios reach.
#
# The module sources are compiled unmodified, exactly as radiant/CMakeLists.txt
# and apps/power_meter compile them into an image. Time is a variable the
# test advances.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_cps_tests)

target_sources(app PRIVATE
  src/test_cps_encode.c
  src/test_cps_cp.c
  src/test_sensor_power.c
  ../../src/ble/radiant_ble_cps_core.c
  ../../src/ble/radiant_ble_sc_core.c
  ../../src/sensor/radiant_sensor_power.c
  ../../src/profiles/radiant_profile_bits.c
  ../../src/profiles/radiant_profile_common.c
  ../../src/profiles/radiant_profile_sched.c
  ../../src/profiles/radiant_profile_schedule.c
  ../../src/profiles/radiant_profile_telemetry.c
  ../../src/profiles/radiant_profile_handoff.c
  ../../src/profiles/radiant_profile_power.c
  ../../src/profiles/radiant_profile_compat.c
  ../../src/profiles/radiant_profile_energy.c
)
target_include_directories(app PRIVATE ../../include)
