# SPDX-License-Identifier: Apache-2.0
#
# radiant/tests/sensor - the kernel-free sensor plumbing on native_sim, with no
# radio and no Bluetooth host: the heart-rate publisher (radiant_sensor_hr)
# and the HRS Measurement encoder it feeds, and the battery mapping (page 82,
# the SDM code, Zephyr BAS values, the OCV lookup), and the settings helper's
# table and rate limit, the RSC Measurement encoder and the running publisher
# (radiant_sensor_rsc, with the two SDM setters faked).
#
# The sources are compiled unmodified, exactly as radiant/CMakeLists.txt
# compiles them into an image. Time is a variable the test advances.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_sensor_tests)

target_sources(app PRIVATE
  src/test_hrs_encode.c
  src/test_sensor_hr.c
  src/test_battery.c
  src/test_sensor_settings.c
  src/test_rscs_encode.c
  src/test_sensor_rsc.c
  ../../src/ble/radiant_ble_hrs_encode.c
  ../../src/sensor/radiant_sensor_hr.c
  ../../src/sensor/radiant_battery_map.c
  ../../src/sensor/radiant_sensor_settings_core.c
  ../../src/ble/radiant_ble_rscs_encode.c
  ../../src/sensor/radiant_sensor_rsc.c
  ../../src/profiles/radiant_profile_common.c
)
target_include_directories(app PRIVATE ../../include)
