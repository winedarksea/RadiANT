# SPDX-License-Identifier: Apache-2.0
#
# The heart-rate sensor (port/hr/) on a CH572. Build: port/ch572/README.md.
# A product passes names from hr_sensor.c in HR_DEFINES, HR_DEVICE_NUMBER=...,
# and CH572_RESCUE_USB_MS=0 to run without a PC.

cmake_minimum_required(VERSION 3.20)
project(ch572_hr C ASM)

set(HR_DEFINES "" CACHE STRING "Overrides, e.g. HR_DEVICE_NUMBER=23199;HR_BPM=60")

get_filename_component(RADIANT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include(${RADIANT_ROOT}/port/baremetal/radiant_baremetal.cmake)
include(${RADIANT_ROOT}/port/ch572/ch572.cmake)

add_executable(ch572_hr ${RADIANT_ROOT}/port/hr/hr_sensor.c
	${RADIANT_ROOT}/port/app/app_console.c ../ch572_app_board.c)
target_include_directories(ch572_hr PRIVATE ${RADIANT_ROOT}/port/app)
target_compile_options(ch572_hr PRIVATE -Wall -Wextra)
target_compile_definitions(ch572_hr PRIVATE ${HR_DEFINES})
radiant_baremetal_add(ch572_hr NO_NOISE_LOG PROFILES hr
	CONFIG_HEADER ${CMAKE_CURRENT_LIST_DIR}/radiant_config.h)
ch572_image(ch572_hr)
ch572_radio(ch572_hr)
