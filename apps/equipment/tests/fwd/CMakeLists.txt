# SPDX-License-Identifier: Apache-2.0
#
# apps/equipment/tests/fwd - the gear changer's forwarding link over
# RadiANT (src/eq_fwd.c, CONFIG_EQUIPMENT_SHIFTING_LINK) on native_sim: a
# primary rear and its front member, each a component core with the
# gear changer kind compiled unmodified, joined by a simulated channel that
# can lose packets either way; and the grouping of the two by buttons
# (src/eq_gpair.c, CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR, src/gpair.c).
# Reached by the ztest job's
# `-T app/apps/equipment/tests`.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(equipment_fwd_tests)

set(radiant ../../../../radiant)
target_sources(app PRIVATE
  src/main.c
  src/gpair.c
  ../../src/eq_fwd.c
  ../../src/eq_gpair.c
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
)
