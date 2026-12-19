# SPDX-License-Identifier: Apache-2.0
#
# The kernel-free half of the dongle's Equipment Component control
# (CONFIG_ANT_DONGLE_ECOMP_CONTROL): the kinds' adapters and command words
# (src/act_kind*.c), the coordinator (src/act_coord.c), the brake-light
# relay (src/act_relay.c) and the MQTT text (src/act_text.c), on native_sim
# with the module's kind codecs compiled unmodified. Reached by the ztest
# job's `-T app/apps/dongle_thread/tests`.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(act_ctrl_test)

set(radiant ../../../../radiant)
set(src ../../src)
target_sources(app PRIVATE
  src/main.c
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
  ${src}/act_relay.c
  ${src}/act_text.c
  ${src}/act_tx.c
  ${radiant}/src/profiles/radiant_profile_actuator.c
  ${radiant}/src/profiles/radiant_act_auth.c
  ${radiant}/src/profiles/radiant_act_core.c
  ${radiant}/src/profiles/radiant_act_fan.c
  ${radiant}/src/profiles/radiant_act_brake.c
  ${radiant}/src/profiles/radiant_act_tire.c
  ${radiant}/src/profiles/radiant_act_strength.c
  ${radiant}/src/profiles/radiant_act_aero.c
  ${radiant}/src/profiles/radiant_act_dropper.c
  ${radiant}/src/profiles/radiant_act_suspension.c
  ${radiant}/src/profiles/radiant_act_shifting.c
  ${radiant}/src/radiant_sec_aes.c
)
target_include_directories(app PRIVATE ${radiant}/include ${src})
target_compile_definitions(app PRIVATE
  CONFIG_RADIANT_SEC=1
  CONFIG_RADIANT_ACT_SLOTS=8
  CONFIG_RADIANT_ACT_STRENGTH_STORED_SETS=4
  CONFIG_RADIANT_ACT_STRENGTH_STORED_ATTEMPTS=8
)
