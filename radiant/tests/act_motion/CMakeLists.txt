# SPDX-License-Identifier: Apache-2.0
#
# radiant/tests/act_motion - a motion in flight when the lock, a degrading
# fault or a low battery arrives (owner ruling 2026-12-19: whatever is least
# likely to cause damage). The kind's default on the real kinds - the gear
# changer finishes a shift (radiant_act_shifting.c), the tire stops a change
# (radiant_act_tire.c, on ../act_tire's fixture) - and a manufacturer's
# radiant_act_motion_policy() overriding it both ways. This binary defines
# the strong policy (test_motion.c); with no override set it returns the
# kind's default, as the core's weak one does.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_act_motion_tests)

target_sources(app PRIVATE
  src/test_motion.c
  ../act_tire/src/fixture.c
  ../../src/profiles/radiant_act_shifting.c
  ../../src/profiles/radiant_act_tire.c
  ../../src/ble/radiant_ble_ecomp_core.c
  ../../src/profiles/radiant_profile_actuator.c
  ../../src/profiles/radiant_act_auth.c
  ../../src/profiles/radiant_act_core.c
  ../../src/radiant_sec_aes.c
  ../../src/ext/radiant_x25519.c
)
target_include_directories(app PRIVATE ../../include ../act_tire/src)
target_compile_definitions(app PRIVATE
  CONFIG_RADIANT_SEC=1
  CONFIG_RADIANT_SEC_PAIRING_X25519=1
  CONFIG_RADIANT_SEC_X25519=1
  CONFIG_RADIANT_ACT_SLOTS=8
  CONFIG_RADIANT_BLE_ECOMP=1
  CONFIG_RADIANT_ACT_TIRE=1
)
