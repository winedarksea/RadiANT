# SPDX-License-Identifier: Apache-2.0
#
# apps/equipment/tests/reset - src/eq_reset.c with src/eq_store.c on a store in
# RAM, with a power cut and a failed write at every one of its writes, and
# apps/common/eq_hold.c, on native_sim; and a gear changer's trim over a restart,
# through the same store. Reached by the ztest job's
# `-T app/apps/equipment/tests`.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(equipment_reset_tests)

set(radiant ../../../../radiant)
target_sources(app PRIVATE
  src/main.c
  src/hold.c
  ../../src/eq_reset.c
  ../../src/eq_store.c
  ../../src/eq_glue.c
  ../../../common/eq_hold.c
  ${radiant}/src/profiles/radiant_profile_actuator.c
  ${radiant}/src/profiles/radiant_act_auth.c
  ${radiant}/src/profiles/radiant_act_core.c
  ${radiant}/src/profiles/radiant_act_shifting.c
  ${radiant}/src/radiant_sec_aes.c
  ${radiant}/src/ext/radiant_x25519.c
)
target_include_directories(app PRIVATE ${radiant}/include ../../src ../../../common)
target_compile_definitions(app PRIVATE
  CONFIG_RADIANT_SEC=1
  CONFIG_RADIANT_SEC_PAIRING_X25519=1
  CONFIG_RADIANT_SEC_X25519=1
  CONFIG_RADIANT_ACT_SLOTS=8
  CONFIG_EQUIPMENT_SETTINGS=1
  CONFIG_EQUIPMENT_LOG_LEVEL=0
)
