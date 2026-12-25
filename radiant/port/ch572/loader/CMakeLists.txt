# SPDX-License-Identifier: Apache-2.0
#
# The CH572's resident loader (port/ch572/README.md, "No button").

cmake_minimum_required(VERSION 3.20)
project(ch572_loader C ASM)

include(${CMAKE_CURRENT_LIST_DIR}/../ch572.cmake)

add_executable(ch572_loader main.c ${CMAKE_CURRENT_LIST_DIR}/../ch572_flash.c)
target_compile_options(ch572_loader PRIVATE -Wall -Wextra)
target_compile_definitions(ch572_loader PRIVATE CH572_USB_PRODUCT="RadiANT CH572 loader")
ch572_image(ch572_loader LOADER)
