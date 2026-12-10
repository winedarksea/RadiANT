# SPDX-License-Identifier: Apache-2.0
#
# The heart-rate node's publish path under test: the beat ring and the
# worker's pass order, against the module's snapshot both radios read
# (radiant_sensor_hr, whose own suite is radiant/tests/sensor).
#
# All three are compiled unmodified, exactly as the application and
# radiant/CMakeLists.txt compile them. None needs a radio, a Bluetooth host or
# a workqueue - the ring needs only <zephyr/sys/atomic.h>, the rest nothing
# at all - so the image is ztest plus these three files, and time is a
# variable the test advances.
#
# CI discovers it because .github/workflows/ci.yml's ztest job passes
# `-T app/apps/hrm_ble/tests`, which walks subdirectories.
#
# On Windows there is no native_sim (no host C compiler); use
# scripts\run_ztest_hw.ps1 -App apps\hrm_ble\tests\publish on a DK.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(hrm_publish_test)

target_sources(app PRIVATE
  src/main.c
  ../../src/hrm_beat_ring.c
  ../../src/hrm_sensor_pass.c
  ../../../../radiant/src/sensor/radiant_sensor_hr.c
)
target_include_directories(app PRIVATE
  ../../src
  ../../../../radiant/include
)
