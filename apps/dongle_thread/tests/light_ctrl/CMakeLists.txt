# SPDX-License-Identifier: Apache-2.0
#
# The dongle's bike light controller (src/light_ctrl.c), under test: the real
# file and radiant's real controller and page codec, against a fake binding
# table, channel map and acknowledged-transfer sink (src/main.c), which plays
# the lights.
#
# On Windows there is no native_sim; use
#   scripts\run_ztest_hw.ps1 -App apps\dongle_thread\tests\light_ctrl
# on a DK.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(light_ctrl_test)

target_sources(app PRIVATE
  src/main.c
  ../../src/light_ctrl.c
  ../../../../radiant/src/profiles/radiant_light_controller.c
  ../../../../radiant/src/profiles/radiant_profile_light.c
  # Page 0xFA's codec, which the controller's group sync command uses.
  ../../../../radiant/src/profiles/radiant_light_sync.c
)
target_include_directories(app PRIVATE
  ../../src
  ../../../common
  ../../../../radiant/include
)
# The app's options light_ctrl.c reads, without the app's Kconfig: self
# channels (ANT_BRIDGE_SELF_CHANNEL_TOP), and the MQTT sink, so the result
# goes to this test's light_ctrl_publish_result() rather than the file's own
# no-op.
target_compile_definitions(app PRIVATE
  CONFIG_ANT_DONGLE_SELF_CHANNELS=4
  CONFIG_ANT_DONGLE_MQTT_SINK=1
)
