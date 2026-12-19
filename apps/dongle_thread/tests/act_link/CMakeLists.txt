# SPDX-License-Identifier: Apache-2.0
#
# The dongle's controller of an Equipment Component (src/act_link.c) end to
# end against apps/equipment's glue (src/eq_glue.c) with the fan and the
# strength kinds, the radiant module's component core and controller
# compiled unmodified, on native_sim; the coordinator (src/act_coord.c) over
# two such links. Reached by the ztest job's `-T app/apps/dongle_thread/tests`.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(act_link_test)

set(radiant ../../../../radiant)
set(src ../../src)
set(equipment ../../../equipment)
target_sources(app PRIVATE
  src/main.c
  ${src}/act_link.c
  ${src}/act_kind.c
  ${src}/act_kind_fan.c
  ${src}/act_kind_brake.c
  ${src}/act_kind_tire.c
  ${src}/act_kind_strength.c
  ${src}/act_kind_aero.c
  ${src}/act_kind_dropper.c
  ${src}/act_kind_suspension.c
  ${src}/act_kind_shifting.c
  ${src}/act_coord.c
  ${src}/act_text.c
  ${equipment}/src/eq_glue.c
  ${radiant}/src/profiles/radiant_profile_actuator.c
  ${radiant}/src/profiles/radiant_act_auth.c
  ${radiant}/src/profiles/radiant_act_core.c
  ${radiant}/src/profiles/radiant_act_controller.c
  ${radiant}/src/profiles/radiant_act_fan.c
  ${radiant}/src/profiles/radiant_act_brake.c
  ${radiant}/src/profiles/radiant_act_tire.c
  ${radiant}/src/profiles/radiant_act_strength.c
  ${radiant}/src/profiles/radiant_act_aero.c
  ${radiant}/src/profiles/radiant_act_dropper.c
  ${radiant}/src/profiles/radiant_act_suspension.c
  ${radiant}/src/profiles/radiant_act_shifting.c
  ${radiant}/src/bridge/radiant_fan_sink.c
  ${radiant}/src/radiant_sec_aes.c
  ${radiant}/src/ext/radiant_x25519.c
)
target_include_directories(app PRIVATE ${radiant}/include ${src} ${equipment}/src)
target_compile_definitions(app PRIVATE
  CONFIG_RADIANT_SEC=1
  CONFIG_RADIANT_SEC_PAIRING_X25519=1
  CONFIG_RADIANT_SEC_X25519=1
  CONFIG_RADIANT_ACT_SLOTS=8
  CONFIG_RADIANT_ACT_STRENGTH_STORED_SETS=4
  CONFIG_RADIANT_ACT_STRENGTH_STORED_ATTEMPTS=8
)
