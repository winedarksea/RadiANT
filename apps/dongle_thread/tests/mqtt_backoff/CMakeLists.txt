# SPDX-License-Identifier: Apache-2.0
#
# The MQTT sink's reconnect backoff (src/mqtt_backoff.h), under test.
#
# Header only: mqtt_backoff.h includes no Zephyr and takes the time as an
# argument, which is the reason it is split from mqtt_sink.c. The sink needs
# a network stack and a broker; the policy is the part that can be tested here.
#
# On Windows there is no native_sim; use
#   scripts\run_ztest_hw.ps1 -App apps\dongle_thread\tests\mqtt_backoff
# on a DK.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(mqtt_backoff_test)

target_sources(app PRIVATE
  src/main.c
  src/avail.c
)
target_include_directories(app PRIVATE
  ../../src
)
