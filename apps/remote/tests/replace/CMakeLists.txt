# SPDX-License-Identifier: Apache-2.0
#
# apps/remote/tests/replace - how a new pairing replaces an old one (rm_multi.c,
# rm_link.c), kernel-free on native_sim against the radiant module's Equipment
# Component core and gear changer, compiled unmodified. The power goes at every
# write of a record. Reached by the ztest job's `-T app/apps/remote/tests`.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remote_replace_tests)

set(radiant ../../../../radiant)
target_sources(app PRIVATE
  src/main.c
  ../../src/rm_link.c
  ../../src/rm_multi.c
  ${radiant}/src/profiles/radiant_act_shifting.c
  ${radiant}/src/ble/radiant_ble_ecomp_core.c
  ${radiant}/src/profiles/radiant_profile_actuator.c
  ${radiant}/src/profiles/radiant_act_auth.c
  ${radiant}/src/profiles/radiant_act_core.c
  ${radiant}/src/profiles/radiant_act_controller.c
  ${radiant}/src/radiant_sec_aes.c
  ${radiant}/src/ext/radiant_x25519.c
)
target_include_directories(app PRIVATE ${radiant}/include ../../src)
target_compile_definitions(app PRIVATE
  CONFIG_RADIANT_SEC=1
  CONFIG_RADIANT_SEC_PAIRING_X25519=1
  CONFIG_RADIANT_SEC_X25519=1
  CONFIG_RADIANT_ACT_SLOTS=8
  CONFIG_RADIANT_BLE_ECOMP=1
  CONFIG_REMOTE_QUIET_LEVER=1
)
