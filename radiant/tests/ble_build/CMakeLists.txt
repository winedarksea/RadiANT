# SPDX-License-Identifier: Apache-2.0
#
# radiant/tests/ble_build - BUILD-ONLY scenarios for the module's GATT glue
# that no application compiles yet: the Cycling Speed and Cadence Service
# (radiant_ble_cscs.c) with its publisher and the ANT+ Bike Speed and Cadence
# master; and (central.conf) the reference BLE central with the BLE source.
# Nothing runs; the scenario fails if the glue stops compiling or
# linking against a real Bluetooth host. The pure halves are run by
# radiant/tests/sensor; a GATT loop test is the BabbleSim phase's job.
#
# Consumed as a Zephyr module, like radiant/tests.

cmake_minimum_required(VERSION 3.20.0)

list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/../..")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_ble_build)

# radiant.ble_build.central builds with CONF_FILE=central.conf instead: the
# reference BLE central, the BLE source and the zbus sink.
if(CONFIG_RADIANT_BLE_CENTRAL)
  target_sources(app PRIVATE src/central.c)
else()
  target_sources(app PRIVATE src/main.c)
endif()
