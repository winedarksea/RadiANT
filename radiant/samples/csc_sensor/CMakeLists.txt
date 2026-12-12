# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)

# The module by relative path, as samples/hr_transmitter explains. In your own
# project a west project entry for RadiANT is enough.
list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/../..")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(csc_sensor)

if(NOT CONFIG_CSC_SENSOR_ANT AND NOT CONFIG_CSC_SENSOR_BLE)
  message(FATAL_ERROR "csc_sensor: turn on CONFIG_CSC_SENSOR_ANT, CONFIG_CSC_SENSOR_BLE or both.")
endif()

# The dual-radio interlock. The nrf backend has `depends on !BT ||
# RADIANT_BACKEND_NRF_GATE_MPSL`, so CONFIG_BT without the MPSL gate builds the
# null radio and the ANT+ side goes silent. CSC_SENSOR_BLE with CSC_SENSOR_ANT
# selects the gate; CONFIG_BT reached any other way does not, and is refused
# here. ant.conf and dual.conf also set CONFIG_RADIANT_BACKEND_REQUIRE_LIVE,
# which refuses the null backend whatever the cause.
if(CONFIG_CSC_SENSOR_ANT AND CONFIG_BT AND NOT CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL
   AND NOT CONFIG_ARCH_POSIX)
  message(FATAL_ERROR
    "csc_sensor: CONFIG_BT is set with the ANT+ side but without "
    "CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL, which builds the null radio. "
    "Turn BLE on with CONFIG_CSC_SENSOR_BLE (dual.conf), which selects the gate.")
endif()

target_sources(app PRIVATE src/main.c)
target_sources_ifdef(CONFIG_CSC_SENSOR_ANT app PRIVATE src/csc_ant.c)
target_sources_ifdef(CONFIG_CSC_SENSOR_BLE app PRIVATE src/csc_ble.c)
