# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
set(R ${CMAKE_CURRENT_SOURCE_DIR}/../../../../radiant)
list(APPEND ZEPHYR_EXTRA_MODULES ${R})
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(bike_light_join)

# The ports' light (light_main.c, included by src/main.c) on the radiant stack
# and the fake radio of radiant/tests. stub/ is its board.
target_sources(app PRIVATE src/main.c
  ${R}/tests/fake_radio.c
  ${R}/src/profiles/radiant_light_master.c
  ${R}/src/profiles/radiant_light_sync.c
  ${R}/src/profiles/radiant_light_beacon.c
  ${R}/src/profiles/radiant_profile_light.c
  ${R}/src/profiles/radiant_profile_common.c
  ${R}/src/profiles/radiant_profile_bits.c
)
# -DLIGHT_GROUP_SYNC=0: without group sync. Not given: light_config.h's default.
if(DEFINED LIGHT_GROUP_SYNC)
  target_compile_definitions(app PRIVATE LIGHT_GROUP_SYNC=${LIGHT_GROUP_SYNC})
endif()
target_include_directories(app PRIVATE stub ../../src ${R}/port/light ${R}/tests)
# Without the console, light_main.c has a function that nothing calls.
set_source_files_properties(src/main.c PROPERTIES COMPILE_OPTIONS -Wno-unused-function)
