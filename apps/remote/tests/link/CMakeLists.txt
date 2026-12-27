# SPDX-License-Identifier: Apache-2.0
#
# apps/remote/tests/link - the remote's kernel-free half (src/rm_link.c) end
# to end against apps/equipment's (src/eq_glue.c, the stub kind) on
# native_sim, with the radiant module's Equipment Component core and
# controller compiled unmodified; and two levers against one gear changer
# (src/two_levers.c). Reached by the ztest job's
# `-T app/apps/remote/tests`.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remote_link_tests)

set(radiant ../../../../radiant)
set(equipment ../../../equipment)
target_sources(app PRIVATE
  src/main.c
  src/two_levers.c
  ../../src/rm_link.c
  ${equipment}/src/eq_glue.c
  ${equipment}/src/kind_stub.c
  ${radiant}/src/profiles/radiant_act_shifting.c
  ${radiant}/src/ble/radiant_ble_ecomp_core.c
  ${radiant}/src/profiles/radiant_profile_actuator.c
  ${radiant}/src/profiles/radiant_act_auth.c
  ${radiant}/src/profiles/radiant_act_core.c
  ${radiant}/src/profiles/radiant_act_controller.c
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
# -DRM_QUIET=1: two_levers.c for levers with CONFIG_REMOTE_QUIET_LEVER (off as shipped)
if(RM_QUIET)
  target_compile_definitions(app PRIVATE CONFIG_REMOTE_QUIET_LEVER=1)
endif()
if(HOLD_NUMBERS)
  target_compile_definitions(app PRIVATE HOLD_NUMBERS=${HOLD_NUMBERS})
endif()
if(TAP_RUNS)
  target_compile_definitions(app PRIVATE TAP_RUNS=${TAP_RUNS})
endif()
if(LEVER_NUMBERS)
  target_compile_definitions(app PRIVATE LEVER_NUMBERS=${LEVER_NUMBERS})
endif()
