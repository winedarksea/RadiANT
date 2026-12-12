# SPDX-License-Identifier: Apache-2.0
#
# The bike light command text (src/light_ctrl_cmd.h), under test. The header
# is pure parsing: the queue, the radio and MQTT stay in src/light_ctrl.c and
# src/mqtt_sink.c.
#
# On Windows there is no native_sim; use
#   scripts\run_ztest_hw.ps1 -App apps\dongle_thread\tests\light_ctrl_cmd
# on a DK.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(light_ctrl_cmd_test)

target_sources(app PRIVATE src/main.c)
target_include_directories(app PRIVATE ../../src)
