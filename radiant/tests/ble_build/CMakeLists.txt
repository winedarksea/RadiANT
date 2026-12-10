# SPDX-License-Identifier: Apache-2.0
#
# radiant/tests/ble_build - BUILD-ONLY scenarios for the module's GATT glue
# that no application compiles yet: the Cycling Speed and Cadence Service
# (radiant_ble_cscs.c) with its publisher and the ANT+ Bike Speed and Cadence
# master. Nothing runs; the scenario fails if the glue stops compiling or
# linking against a real Bluetooth host. The pure halves are run by
# radiant/tests/sensor; a GATT loop test is the BabbleSim phase's job.
#
# Consumed as a Zephyr module, like radiant/tests.

cmake_minimum_required(VERSION 3.20.0)

list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/../..")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_ble_build)

target_sources(app PRIVATE src/main.c)
