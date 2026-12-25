# SPDX-License-Identifier: Apache-2.0
#
# port/phy62xx/rx_bench off the chip: its kernel-free logic (rxb_core.h), and
# corrupted heart-rate frames through the real stack with CRC repair and the
# payload check on, as that image configures them, with the fake radio in the
# backend's place.
#
# RXB_MODEL_FRAMES (cmake) scales the module-level runs; the record in
# port/phy62xx/rx_bench/README.md used 20000000.

cmake_minimum_required(VERSION 3.20.0)

# Two levels up: the module root is radiant/, this is
# radiant/tests/phy62xx_rx_bench.
list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/../..")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_phy62xx_rx_bench_tests)

file(GLOB suite_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c")
target_sources(app PRIVATE ${suite_sources}
  "${CMAKE_CURRENT_SOURCE_DIR}/../fake_radio.c")
target_include_directories(app PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/.."
  "${CMAKE_CURRENT_SOURCE_DIR}/../../src/ant_api"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../port/phy62xx/rx_bench")
if(RXB_MODEL_FRAMES)
  target_compile_definitions(app PRIVATE RXB_MODEL_FRAMES=${RXB_MODEL_FRAMES})
endif()
