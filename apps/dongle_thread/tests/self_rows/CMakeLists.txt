# SPDX-License-Identifier: Apache-2.0
#
# The pairing window's discovery rows and their order (src/self_rows.h), under
# test. The header is pure: the radio calls stay in src/self_channels.c.
#
# The table is built from Kconfig symbols this test project does not have, so
# each source file below compiles the header with its own set defined on the
# command line: rows_ecomp.c as the controller dongle (ECOMP_CONTROL,
# PROFILES_EXTRA, RADAR, BIKE_LIGHTS), rows_sensors.c as the plain bridge
# with every sensor row and no controller.
#
# On Windows there is no native_sim; use
#   scripts\run_ztest_hw.ps1 -App apps\dongle_thread\tests\self_rows
# on a DK.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(self_rows_test)

target_sources(app PRIVATE
  src/main.c
  src/rows_ecomp.c
  src/rows_sensors.c
)
target_include_directories(app PRIVATE
  src
  ../../src
  ../../../../radiant/include
)
set_source_files_properties(src/rows_ecomp.c PROPERTIES COMPILE_DEFINITIONS
  "CONFIG_ANT_DONGLE_ECOMP_CONTROL=1;CONFIG_ANT_DONGLE_PROFILES_EXTRA=1;CONFIG_ANT_DONGLE_RADAR=1;CONFIG_ANT_DONGLE_BIKE_LIGHTS=1")
set_source_files_properties(src/rows_sensors.c PROPERTIES COMPILE_DEFINITIONS
  "CONFIG_ANT_DONGLE_PROFILES_EXTRA=1;CONFIG_ANT_DONGLE_RADAR=1;CONFIG_ANT_DONGLE_BIKE_LIGHTS=1")
