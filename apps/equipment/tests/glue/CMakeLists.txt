# SPDX-License-Identifier: Apache-2.0
#
# apps/equipment/tests/glue - the app's kernel-free half (src/eq_glue.c) and
# the stub kind (src/kind_stub.c) on native_sim, against the radiant
# module's Equipment Component core and controller compiled unmodified, as
# radiant/tests/act compiles them. Reached by the ztest job's
# `-T app/apps/equipment/tests`.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(equipment_glue_tests)

set(radiant ../../../../radiant)
target_sources(app PRIVATE
  src/main.c
  ../../src/eq_glue.c
  # the strength acceptance run's count
  ../../src/eq_strength_accept.c
  ../../src/kind_stub.c
  ${radiant}/src/profiles/radiant_profile_actuator.c
  ${radiant}/src/profiles/radiant_act_auth.c
  ${radiant}/src/profiles/radiant_act_core.c
  ${radiant}/src/profiles/radiant_act_controller.c
  # the tire, for its persisting list (parameter 29)
  ${radiant}/src/profiles/radiant_act_tire.c
  # the fan and the aero element, for a board flashed from one to the other
  ${radiant}/src/profiles/radiant_act_fan.c
  ${radiant}/src/profiles/radiant_act_aero.c
  ${radiant}/src/radiant_sec_aes.c
  ${radiant}/src/ext/radiant_x25519.c
)
target_include_directories(app PRIVATE ${radiant}/include ../../src)
target_compile_definitions(app PRIVATE
  CONFIG_RADIANT_SEC=1
  CONFIG_RADIANT_SEC_PAIRING_X25519=1
  CONFIG_RADIANT_SEC_X25519=1
  CONFIG_RADIANT_ACT_SLOTS=8
  CONFIG_EQUIPMENT_KIND_STUB=1
  # the battery source's glue (eq_glue_battery), off in a default build
  CONFIG_EQUIPMENT_BATTERY=1
)
# equipment.glue.l4_all: the app built with level 4 for every BLE operation
if(EQ_L4_ALL)
  target_compile_definitions(app PRIVATE CONFIG_RADIANT_BLE_ECOMP_L4_ALL=1)
endif()
