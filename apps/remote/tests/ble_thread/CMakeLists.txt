# SPDX-License-Identifier: Apache-2.0
#
# apps/remote/tests/ble_thread - the Bluetooth lever's own thread, its queue and its sleep
# (src/main_ble.c, unmodified) on native_sim. src/main.c here implements the calls of the
# Bluetooth host that it makes, and a component that connects and answers every write with
# success. Reached by the ztest job's `-T app/apps/remote/tests`.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remote_ble_thread_tests)

set(radiant ../../../../radiant)
# its main() is the test's to call
set_source_files_properties(../../src/main_ble.c PROPERTIES COMPILE_DEFINITIONS "main=remote_main")
target_sources(app PRIVATE
  src/main.c
  ../../src/main_ble.c
  ../../src/rm_ble.c
  ../../src/rm_wait.c
  ../../../common/restart_record.c
  ${radiant}/src/profiles/radiant_profile_actuator.c
)
target_include_directories(app PRIVATE ${radiant}/include ../../src ../../../common)
# There is no Bluetooth host in this build: only its headers are used, with the options of
# shift_lever_ble.conf that change them, and the section for its connection callbacks.
zephyr_linker_sources(SECTIONS bt_conn_cb.ld)
target_compile_definitions(app PRIVATE
  CONFIG_BT_SMP=1
  CONFIG_BT_SMP_APP_PAIRING_ACCEPT=1
  CONFIG_BT_GATT_AUTO_DISCOVER_CCC=1
  CONFIG_BT_MAX_PAIRED=2
  CONFIG_BT_CTLR_PRIVACY=1
  CONFIG_REMOTE_LOG_LEVEL=0
  CONFIG_REMOTE_BLE=1
  CONFIG_REMOTE_BLE_IDLE_S=1200
  CONFIG_REMOTE_BUTTON_PAIR=1
  CONFIG_REMOTE_KEEPALIVE_MS=100
  CONFIG_REMOTE_HOLD_MAX_S=60
  CONFIG_REMOTE_FN_SW0=0x10
  CONFIG_REMOTE_FN_SW1=0x11
  CONFIG_REMOTE_FN_SW2=0x12
  CONFIG_REMOTE_FN_SW3=0x13
  CONFIG_REMOTE_SIDE=0
  CONFIG_APP_RESTART=1
  CONFIG_APP_RESTART_WATCHDOG_MS=20000
)
