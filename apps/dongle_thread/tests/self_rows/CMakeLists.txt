# SPDX-License-Identifier: Apache-2.0
#
# The pairing window's discovery rows and their order (src/self_rows.h), under
# test. The header is pure: the radio calls stay in src/self_channels.c.
#
# The table is built from Kconfig symbols this test project does not have, so
# each source file below compiles the header with its own set defined on the
# command line: rows_ecomp.c as the controller dongle (ECOMP_CONTROL,
# PROFILES_EXTRA, RADAR, BIKE_LIGHTS), rows_sensors.c as the plain bridge
# with every sensor row and no controller, rows_bench.c as bench_ecomp.conf
# (the controller with BIKE_SPEED, no RADAR).
#
# chan_bridge.c and chan_matter.c compile apps/common/ant_serial_bridge.h with
# the self channel count read off bridge.conf and matter.conf (and the RD link
# where that image has it), so the test sees the shipped numbers, not a copy
# of them (owner ruling 60: four on the MQTT bridge, and the host keeps Zwift's
# channels 0-3).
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
  src/rows_bench.c
  src/chan_bridge.c
  src/chan_matter.c
)
target_include_directories(app PRIVATE
  src
  ../../src
  ../../../common
  ../../../../radiant/include
)
set_source_files_properties(src/rows_ecomp.c PROPERTIES COMPILE_DEFINITIONS
  "CONFIG_ANT_DONGLE_ECOMP_CONTROL=1;CONFIG_ANT_DONGLE_PROFILES_EXTRA=1;CONFIG_ANT_DONGLE_RADAR=1;CONFIG_ANT_DONGLE_BIKE_LIGHTS=1")
set_source_files_properties(src/rows_sensors.c PROPERTIES COMPILE_DEFINITIONS
  "CONFIG_ANT_DONGLE_PROFILES_EXTRA=1;CONFIG_ANT_DONGLE_RADAR=1;CONFIG_ANT_DONGLE_BIKE_LIGHTS=1")
set_source_files_properties(src/rows_bench.c PROPERTIES COMPILE_DEFINITIONS
  "CONFIG_ANT_DONGLE_ECOMP_CONTROL=1;CONFIG_ANT_DONGLE_PROFILES_EXTRA=1;CONFIG_ANT_DONGLE_BIKE_LIGHTS=1;CONFIG_ANT_DONGLE_BIKE_SPEED=1")

# The count a fragment sets, and whether it has the RD link. The RD link is on
# with CONFIG_ANT_DONGLE_PROFILES_EXTRA (Kconfig: default y with it, and the
# Matter image turns PROFILES_EXTRA on by default) unless the fragment turns it
# off. A fragment that does not set the count fails the configure step.
function(self_rows_read_conf conf has_extra out_n out_rd)
  set(path ${CMAKE_CURRENT_SOURCE_DIR}/../../${conf})
  file(STRINGS ${path} n_line REGEX "^CONFIG_ANT_DONGLE_SELF_CHANNELS=[0-9]+")
  list(LENGTH n_line n_count)
  if(NOT n_count EQUAL 1)
    message(FATAL_ERROR "${conf}: expected one CONFIG_ANT_DONGLE_SELF_CHANNELS line, found ${n_count}")
  endif()
  string(REGEX REPLACE "^CONFIG_ANT_DONGLE_SELF_CHANNELS=([0-9]+).*" "\\1" n "${n_line}")
  file(STRINGS ${path} extra_line REGEX "^CONFIG_ANT_DONGLE_PROFILES_EXTRA=y")
  file(STRINGS ${path} rd_off_line REGEX "^CONFIG_ANT_DONGLE_RD_LINK=n")
  set(rd 0)
  if((has_extra OR extra_line) AND NOT rd_off_line)
    set(rd 1)
  endif()
  set(${out_n} ${n} PARENT_SCOPE)
  set(${out_rd} ${rd} PARENT_SCOPE)
endfunction()

self_rows_read_conf(bridge.conf FALSE bridge_n bridge_rd)
self_rows_read_conf(matter.conf TRUE matter_n matter_rd)
set(bridge_defs "CONFIG_ANT_DONGLE_SELF_CHANNELS=${bridge_n}")
if(bridge_rd)
  list(APPEND bridge_defs "CONFIG_ANT_DONGLE_RD_LINK=1")
endif()
set(matter_defs "CONFIG_ANT_DONGLE_SELF_CHANNELS=${matter_n}")
if(matter_rd)
  list(APPEND matter_defs "CONFIG_ANT_DONGLE_RD_LINK=1")
endif()
set_source_files_properties(src/chan_bridge.c PROPERTIES COMPILE_DEFINITIONS "${bridge_defs}")
set_source_files_properties(src/chan_matter.c PROPERTIES COMPILE_DEFINITIONS "${matter_defs}")
