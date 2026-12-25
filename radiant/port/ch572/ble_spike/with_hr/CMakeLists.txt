# SPDX-License-Identifier: Apache-2.0
#
# ble_spike/with_hr - the spike's BLE link beside the RadiANT heart-rate
# sensor (port/hr/), one radio. Build: port/ch572/README.md.

cmake_minimum_required(VERSION 3.20)
project(ch572_ble_hr C ASM)

get_filename_component(RADIANT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
include(${RADIANT_ROOT}/port/baremetal/radiant_baremetal.cmake)
# A BLE answer is due 150 us after the packet: no room for flash.
set(CH572_RF_IN_SRAM ON)
include(${RADIANT_ROOT}/port/ch572/ch572.cmake)

add_executable(ch572_ble_hr ${RADIANT_ROOT}/port/hr/hr_sensor.c
	${RADIANT_ROOT}/port/app/app_console.c board.c ../ble_link.c ../att.c
	${RADIANT_ROOT}/src/ble/radiant_ble_ftms_core.c
	${RADIANT_ROOT}/src/ble/radiant_ble_ftms_data.c)
target_include_directories(ch572_ble_hr PRIVATE ${RADIANT_ROOT}/port/app ${CMAKE_CURRENT_LIST_DIR}/..)
target_compile_options(ch572_ble_hr PRIVATE -Wall -Wextra)
target_compile_definitions(ch572_ble_hr PRIVATE CH572_RADIO_GUEST=1 LOOP_US=800u
	RS_FAST=) # RadiANT's replies can wait for flash, BLE's cannot
option(BLE_TRACE "Keep the last radio events, and stop at a misplaced packet" OFF)
if(BLE_TRACE)
	target_compile_definitions(ch572_ble_hr PRIVATE BLE_TRACE=1)
	target_link_options(ch572_ble_hr PRIVATE -Wl,--defsym=CH572_STACK_MIN=1280)
else()
	target_link_options(ch572_ble_hr PRIVATE -Wl,--defsym=CH572_STACK_MIN=1536)
endif()

radiant_baremetal_add(ch572_ble_hr NO_NOISE_LOG PROFILES hr
	CONFIG_HEADER ${RADIANT_ROOT}/port/ch572/hr/radiant_config.h)
ch572_image(ch572_ble_hr)
ch572_radio(ch572_ble_hr)
