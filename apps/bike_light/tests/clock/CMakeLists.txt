# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(bike_light_clock)

target_sources(app PRIVATE src/main.c src/glue.c src/net.c src/group.c src/duty.c src/slot.c
  src/button.c src/devnum.c src/steady.c src/step.c)
target_include_directories(app PRIVATE ../../src ../../../../radiant/include)
# steady.c tests the default button lists of a steady-only light, button.c those
# of any other: the ports' from their light_config.h (stub/ stands in for a
# chip's config), the Zephyr build's from its Kconfig.
file(STRINGS ../../Kconfig modes_line
  REGEX "default \"[0-9,]+\" if BIKE_LIGHT_PWM && BIKE_LIGHT_STEADY_ONLY")
if(NOT modes_line MATCHES "\"([0-9,]+)\"")
  message(FATAL_ERROR "no steady-only BIKE_LIGHT_BUTTON_MODES default in ../../Kconfig")
endif()
set(steady_modes ${CMAKE_MATCH_1})
file(STRINGS ../../Kconfig modes_lines REGEX "default \"[0-9,]+\"")
list(FILTER modes_lines EXCLUDE REGEX "STEADY_ONLY")
set(dim_modes ${modes_lines})
list(FILTER dim_modes INCLUDE REGEX "if BIKE_LIGHT_PWM")
list(FILTER modes_lines EXCLUDE REGEX " if ")
if(NOT dim_modes MATCHES "^[^;]*\"([0-9,]+)\"[^;]*$")
  message(FATAL_ERROR "no BIKE_LIGHT_BUTTON_MODES default for a light that dims in ../../Kconfig")
endif()
set(dim_modes ${CMAKE_MATCH_1})
if(NOT modes_lines MATCHES "^[^;]*\"([0-9,]+)\"[^;]*$")
  message(FATAL_ERROR "no plain BIKE_LIGHT_BUTTON_MODES default in ../../Kconfig")
endif()
set(plain_modes ${CMAKE_MATCH_1})
set_source_files_properties(src/button.c PROPERTIES
  COMPILE_DEFINITIONS "KCONFIG_BUTTON_MODES_DIM=${dim_modes};KCONFIG_BUTTON_MODES=${plain_modes}"
  INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/stub;${CMAKE_CURRENT_SOURCE_DIR}/../../../../radiant/port/light")
set_source_files_properties(src/steady.c PROPERTIES
  COMPILE_DEFINITIONS "STEADY_KCONFIG_BUTTON_MODES=${steady_modes}"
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
