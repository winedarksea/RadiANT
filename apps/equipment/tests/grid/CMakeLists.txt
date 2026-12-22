# SPDX-License-Identifier: Apache-2.0
#
# apps/equipment/tests/grid - the standby grid (docs/radiant-actuator.md
# 13.3) as a controller at 8190 counts hears it, one slot in 30, at every one
# of the 30 phases: a lever (apps/remote's rm_link.c) pairs, joins and
# presses, and a rear (src/eq_gpair.c) groups with a front. The slots, the
# reply times and the failed bursts are the radio's; radiant's core and
# controller and the gear changer are compiled unmodified. Reached by the
# ztest job's `-T app/apps/equipment/tests`.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(equipment_grid_tests)

set(radiant ../../../../radiant)
set(remote ../../../remote)
target_sources(app PRIVATE
  src/main.c
  ../../src/eq_gpair.c
  ${remote}/src/rm_link.c
  ${radiant}/src/profiles/radiant_act_shifting.c
  ${radiant}/src/ble/radiant_ble_ecomp_core.c
  ${radiant}/src/profiles/radiant_profile_actuator.c
  ${radiant}/src/profiles/radiant_act_auth.c
  ${radiant}/src/profiles/radiant_act_core.c
  ${radiant}/src/profiles/radiant_act_controller.c
  ${radiant}/src/radiant_sec_aes.c
  ${radiant}/src/ext/radiant_x25519.c
)
target_include_directories(app PRIVATE ${radiant}/include ../../src ${remote}/src)
target_compile_definitions(app PRIVATE
  CONFIG_RADIANT_SEC=1
  CONFIG_RADIANT_SEC_PAIRING_X25519=1
  CONFIG_RADIANT_SEC_X25519=1
  CONFIG_RADIANT_ACT_SLOTS=8
  CONFIG_RADIANT_BLE_ECOMP=1
)
