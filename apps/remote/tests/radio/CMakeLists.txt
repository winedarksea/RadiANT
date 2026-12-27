# SPDX-License-Identifier: Apache-2.0
#
# apps/remote/tests/radio - the remote's radio half on native_sim: the
# application's own main.c, its thread, its queue and its buttons (-DRM_MULTI=1: a
# pod with two places), against a simulated radio (src/main.c here implements the
# radiant_ant_* calls it makes) with two gear changers on the air. Reached by
# the ztest job's `-T app/apps/remote/tests`.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remote_radio_tests)

set(radiant ../../../../radiant)
if(NOT RM_BUTTONS)
  set(RM_BUTTONS 4)
endif()
if(RM_MULTI)
  target_sources(app PRIVATE ../../src/main_multi.c)
  target_compile_definitions(app PRIVATE CONFIG_REMOTE_MULTI=1 CONFIG_REMOTE_LINKS=2)
endif()
# as prj.conf has it; -DRM_NO_OFFSET=1: a build without the option
if(NOT RM_NO_OFFSET)
  target_compile_definitions(app PRIVATE CONFIG_RADIANT_MASTER_STANDBY=1
    CONFIG_RADIANT_FAST_SLOT_OFFSET=1)
endif()
# -DRM_QUIET=1: levers with the option that is off as shipped
if(RM_QUIET)
  target_compile_definitions(app PRIVATE CONFIG_REMOTE_QUIET_LEVER=1
    CONFIG_RADIANT_ANT_ANSWER_FILTER=1)
endif()
# its main() is the test's to call
set_source_files_properties(../../src/main.c PROPERTIES COMPILE_DEFINITIONS "main=remote_main")
target_sources(app PRIVATE
  src/main.c
  ../../src/main.c
  ../../src/rm_link.c
  ../../src/rm_multi.c
  ../../src/rm_wait.c
  ../../../common/restart_record.c
  ../../src/rm_btn.c
  ../../src/rm_buttons.c
  ../../../common/eq_hold.c
  ${radiant}/src/profiles/radiant_act_shifting.c
  ${radiant}/src/ble/radiant_ble_ecomp_core.c
  ${radiant}/src/profiles/radiant_profile_actuator.c
  ${radiant}/src/profiles/radiant_act_auth.c
  ${radiant}/src/profiles/radiant_act_core.c
  ${radiant}/src/profiles/radiant_act_controller.c
  ${radiant}/src/radiant_sec_aes.c
  ${radiant}/src/ext/radiant_x25519.c
)
target_include_directories(app PRIVATE ${radiant}/include ../../src ../../../common)
target_compile_definitions(app PRIVATE
  CONFIG_RADIANT_SEC=1
  CONFIG_RADIANT_SEC_PAIRING_X25519=1
  CONFIG_RADIANT_SEC_X25519=1
  CONFIG_RADIANT_ACT_SLOTS=8
  CONFIG_RADIANT_BLE_ECOMP=1
  CONFIG_REMOTE_LOG_LEVEL=0
  CONFIG_REMOTE_DEVICE_TYPE=0x67
  CONFIG_REMOTE_BUTTON_PAIR=1
  CONFIG_REMOTE_PERIOD=8192
  CONFIG_REMOTE_KEEPALIVE_MS=100
  CONFIG_REMOTE_HOLD_MAX_S=60
  CONFIG_REMOTE_LINGER_MS=3000
  CONFIG_REMOTE_FN_SW0=0x10
  CONFIG_REMOTE_FN_SW1=0x11
  CONFIG_REMOTE_FN_SW2=0x12
  CONFIG_REMOTE_FN_SW3=0x13
  CONFIG_REMOTE_SIDE=0
  CONFIG_REMOTE_BUTTONS=${RM_BUTTONS}
  CONFIG_APP_RESTART=1
  CONFIG_APP_RESTART_WATCHDOG_MS=20000
)
