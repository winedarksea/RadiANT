# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(bike_light_clock)

target_sources(app PRIVATE src/main.c src/glue.c src/net.c src/group.c src/duty.c src/slot.c
  src/button.c src/devnum.c src/steady.c)
target_include_directories(app PRIVATE ../../src ../../../../radiant/include)
# steady.c tests the default button lists of a steady-only light: the ports'
# from their light_config.h (stub/ stands in for a chip's config), the Zephyr
# build's from its Kconfig.
file(STRINGS ../../Kconfig modes_line
  REGEX "default \"[0-9,]+\" if BIKE_LIGHT_PWM && BIKE_LIGHT_STEADY_ONLY")
if(NOT modes_line MATCHES "\"([0-9,]+)\"")
  message(FATAL_ERROR "no steady-only BIKE_LIGHT_BUTTON_MODES default in ../../Kconfig")
endif()
set_source_files_properties(src/steady.c PROPERTIES
  COMPILE_DEFINITIONS "STEADY_KCONFIG_BUTTON_MODES=${CMAKE_MATCH_1}"
  INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/stub;${CMAKE_CURRENT_SOURCE_DIR}/../../../../radiant/port/light")
# -DLIGHT_SYNC_MANY=10: ten times the seeds of group.c's test_many_seeds.
if(DEFINED LIGHT_SYNC_MANY)
  target_compile_definitions(app PRIVATE MANY=${LIGHT_SYNC_MANY}u)
endif()
# light_glue.h runs radiant_light_master: the light and what it links against.
target_sources(app PRIVATE
  ../../../../radiant/src/profiles/radiant_light_master.c
  ../../../../radiant/src/profiles/radiant_light_sync.c
  ../../../../radiant/src/profiles/radiant_light_beacon.c
  ../../../../radiant/src/profiles/radiant_profile_light.c
  ../../../../radiant/src/profiles/radiant_profile_common.c
  ../../../../radiant/src/profiles/radiant_profile_bits.c
  # light_devnum.h: which numbers are hard to receive.
  ../../../../radiant/src/radiant_frame.c
)
