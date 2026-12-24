# SPDX-License-Identifier: Apache-2.0
#
# apps/equipment/tests/lossy - a pairing, the join and a grouping over a room
# that loses frames, both ways (src/main.c). A lever (apps/remote's rm_link.c) and a
# rear (src/eq_gpair.c) against radiant's core and the gear changer, all compiled
# unmodified. Reached by the ztest job's `-T app/apps/equipment/tests`.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(equipment_lossy_tests)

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
