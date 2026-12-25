# SPDX-License-Identifier: Apache-2.0
#
# ble_spike - can the CH572's radio library keep BLE's timing? Build:
# port/ch572/README.md.

cmake_minimum_required(VERSION 3.20)
project(ch572_ble_spike C ASM)

set(CH572_RF_IN_SRAM ON)
include(${CMAKE_CURRENT_LIST_DIR}/../ch572.cmake)

get_filename_component(RADIANT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
add_executable(ch572_ble_spike main.c ble_link.c att.c ../ch572_mem.c
	${RADIANT_ROOT}/src/ble/radiant_ble_ftms_core.c ${RADIANT_ROOT}/src/ble/radiant_ble_ftms_data.c)
target_include_directories(ch572_ble_spike PRIVATE ${RADIANT_ROOT}/include)
target_compile_options(ch572_ble_spike PRIVATE -Wall -Wextra)
ch572_image(ch572_ble_spike)
target_include_directories(ch572_ble_spike SYSTEM PRIVATE ${CH572_SDK_DIR}/EXAM/RF/LIB)
target_link_libraries(ch572_ble_spike PRIVATE ${CH572_SDK_DIR}/EXAM/RF/LIB/libCH57xRF.a)
