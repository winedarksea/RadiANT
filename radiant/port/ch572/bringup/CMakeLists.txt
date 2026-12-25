# SPDX-License-Identifier: Apache-2.0
#
# The CH572's bring-up image: a USB console and the ways back into the
# bootloader, no radio (port/ch572/README.md).

cmake_minimum_required(VERSION 3.20)
project(ch572_bringup C ASM)

include(${CMAKE_CURRENT_LIST_DIR}/../ch572.cmake)

set(BRINGUP_DEFINES "" CACHE STRING "e.g. BRINGUP_TAG=\"b\" or CH572_RESCUE_USB_MS=0u")

add_executable(ch572_bringup main.c)
target_compile_options(ch572_bringup PRIVATE -Wall -Wextra)
target_compile_definitions(ch572_bringup PRIVATE ${BRINGUP_DEFINES})
ch572_image(ch572_bringup)
