# SPDX-License-Identifier: Apache-2.0
#
# radiant/tests/bsim/central - the test central image of the BabbleSim GATT
# loop tests: discovers, subscribes, writes the control points and decodes
# with radiant_ble_decode, through the stock-API helper in src/loop_central.c.
# Run against ../peripheral by the scripts in ../test_scripts
# (docs/testing.md, "BabbleSim GATT loop tests").

cmake_minimum_required(VERSION 3.20.0)

list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/../../..")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_bsim_central)

add_subdirectory(${ZEPHYR_BASE}/tests/bsim/babblekit babblekit)
target_link_libraries(app PRIVATE babblekit)

target_sources(app PRIVATE src/main.c src/central_tests.c src/loop_central.c)
target_include_directories(app PRIVATE ../common)

zephyr_include_directories(
  ${BSIM_COMPONENTS_PATH}/libUtilv1/src/
  ${BSIM_COMPONENTS_PATH}/libPhyComv1/src/
  )
