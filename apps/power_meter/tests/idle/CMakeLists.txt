# SPDX-License-Identifier: Apache-2.0
#
# The power meter's idle-sleep decision and sw0 toggle (src/meter_idle.c),
# under test. Pure functions: no radiant, no backend, no kernel objects.
#
# CI reaches it through .github/workflows/ci.yml's
# `-T app/apps/power_meter/tests`.
#
# On Windows there is no native_sim; use
#   scripts\run_ztest_hw.ps1 -App apps\power_meter\tests\idle
# on a DK.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(power_meter_idle_test)

target_sources(app PRIVATE
  src/main.c
  ../../src/meter_idle.c
)
target_include_directories(app PRIVATE ../../src)
