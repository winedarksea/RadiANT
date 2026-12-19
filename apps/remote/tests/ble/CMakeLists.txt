# SPDX-License-Identifier: Apache-2.0
#
# apps/remote/tests/ble - the BLE lever's kernel-free half (src/rm_ble.c)
# end to end against apps/equipment's core (src/eq_glue.c, the stub kind)
# wrapped by the Equipment Component Service's BLE binding
# (radiant_ble_ecomp_core.c), all compiled unmodified, over a simulated
# GATT link; and the component's call collector (eq_ble_call.c). Reached by
# the ztest job's `-T app/apps/remote/tests`.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remote_ble_tests)

set(radiant ../../../../radiant)
set(equipment ../../../equipment)
target_sources(app PRIVATE
  src/main.c
  ../../src/rm_ble.c
  ${equipment}/src/eq_glue.c
  ${equipment}/src/eq_ble_call.c
  ${equipment}/src/kind_stub.c
  ${radiant}/src/ble/radiant_ble_ecomp_core.c
  ${radiant}/src/profiles/radiant_profile_actuator.c
  ${radiant}/src/profiles/radiant_act_auth.c
  ${radiant}/src/profiles/radiant_act_core.c
  ${radiant}/src/radiant_sec_aes.c
  ${radiant}/src/ext/radiant_x25519.c
)
target_include_directories(app PRIVATE ${radiant}/include ../../src ${equipment}/src)
target_compile_definitions(app PRIVATE
  CONFIG_RADIANT_SEC=1
  CONFIG_RADIANT_SEC_PAIRING_X25519=1
  CONFIG_RADIANT_SEC_X25519=1
  CONFIG_RADIANT_ACT_SLOTS=8
  CONFIG_RADIANT_BLE_ECOMP=1
  CONFIG_EQUIPMENT_KIND_STUB=1
)
