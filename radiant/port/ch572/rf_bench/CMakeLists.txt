# SPDX-License-Identifier: Apache-2.0
#
# The CH572's radio under a bench's hands: no RadiANT core, only its radio
# backend (main.c). Build: port/ch572/README.md.

cmake_minimum_required(VERSION 3.20)
project(ch572_rf_bench C ASM)

get_filename_component(RADIANT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include(${RADIANT_ROOT}/port/ch572/ch572.cmake)

add_executable(ch572_rf_bench main.c)
target_include_directories(ch572_rf_bench PRIVATE ${RADIANT_ROOT}/include)
target_compile_options(ch572_rf_bench PRIVATE -Wall -Wextra)
ch572_image(ch572_rf_bench)
ch572_radio(ch572_rf_bench)
