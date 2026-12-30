# SPDX-License-Identifier: Apache-2.0
#
# The radiant_api composition test application.
#
# ── Why this is a second application and not a suite in ../src ───────────────
#
# radiant/src/ant_api/radiant_ant.c (radiant_api.c, before it moved out of radiant -
# see radiant/include/radiant/radiant_msg.h for why) is the only
# module in radiant's orbit with no ztest coverage, and the whole
# master-exchange path lives in it: every module underneath is tested and the
# composition is not. That gap is where the "a master answers the first slave
# exchange and none after it" bug lived, and closing it turns a two-board
# human-gated experiment into a 40-second run.
#
# The obvious move - add it to the parent application's own suite - does not
# link. radiant_event_crit_enter(), radiant_event_crit_exit() and
# radiant_event_wakeup() are port hooks, and ../src/test_event.c defines its own
# versions of all three; ../src/test_channel.c likewise defines
# radiant_channel_event_out(). radiant_ant.c defines the production
# versions of the same four symbols (plus radiant_on_message()), so the two
# would collide at link - and if the collision were resolved in
# radiant_ant.c's favour it would change what those 187 tests assert,
# which is worse than a link error because it is quiet.
#
# So: a sibling application, sharing ../fake_radio.c and the module itself, with
# ../src/ deliberately out of the glob. Nothing in the existing suite changes,
# and CI's `twister -T app/radiant/tests` walks subdirectories, so
# testcase.yaml here is picked up with no workflow edit.

cmake_minimum_required(VERSION 3.20.0)

# Two levels up: the module root is radiant/, this is radiant/tests/api.
list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/../..")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_api_tests)

# Same glob rule as the parent application: a new suite is a new file in src/
# and this file does not change. The parent's glob does not reach in here and
# this one does not reach out there, which is what keeps the two link images
# separate.
file(GLOB suite_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c")
# src/bridge_burst_bufs.c includes apps/common/ant_serial_bridge.c for its
# burst-buffer ledger, which test_api.c runs from the real core's transfer
# events. Guarded like the parent's bridge suites, so this application still
# configures when radiant/ is built away from the rest of the repository.
# The bridge asserts 32 channels, so radiant.api.ch4 builds without it.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../../apps/common/ant_serial_bridge.c" AND
   CONFIG_RADIANT_MAX_CHANNELS EQUAL 32)
  target_compile_definitions(app PRIVATE RADIANT_TESTS_HAVE_BRIDGE=1)
else()
  list(REMOVE_ITEM suite_sources "${CMAKE_CURRENT_SOURCE_DIR}/src/bridge_burst_bufs.c")
endif()
# test_light_beacon_send.c runs apps/bike_light's beacon channel on the real core.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../../apps/bike_light/src/light_beacon_radio.h")
  target_include_directories(app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../../apps/bike_light/src")
  if(NOT CONFIG_RADIANT_PROFILES)
    target_sources(app PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/../../src/profiles/radiant_light_beacon.c"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../src/profiles/radiant_light_master.c"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../src/profiles/radiant_light_sync.c"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../src/profiles/radiant_profile_light.c"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../src/profiles/radiant_profile_common.c"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../src/profiles/radiant_profile_bits.c")
  endif()
else()
  list(REMOVE_ITEM suite_sources "${CMAKE_CURRENT_SOURCE_DIR}/src/test_light_beacon_send.c")
endif()
target_sources(app PRIVATE ${suite_sources})

# A profile file, so the module leaves it out here. test_api.c hands a sensor off
# onto a channel that repairs CRC errors.
if(CONFIG_RADIANT_CRC_REPAIR AND NOT CONFIG_RADIANT_PROFILES)
  target_sources(app PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/profiles/radiant_profile_handoff.c")
endif()

# The mock radio, shared with the parent application rather than copied. It is
# the HAL implementation for this image too - prj.conf selects
# CONFIG_RADIANT_BACKEND_NONE for the same reason.
target_sources(app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../fake_radio.c")

# The adapter under test is compiled by the module, through
# CONFIG_RADIANT_ANT_API=y in prj.conf - the same door a real application uses.

# ../ so a suite writes #include "fake_radio.h", the same spelling the parent's
# suites use. ../../src/ant_api is for the adapter's private headers; the public
# ones come from the module's own zephyr_include_directories().
target_include_directories(app PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/.."
  "${CMAKE_CURRENT_SOURCE_DIR}/../../src/ant_api")
