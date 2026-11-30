# SPDX-License-Identifier: Apache-2.0
#
# Device provenance's nRF52840 shell self-test (provenance package 5): the
# PSA seam on Oberon (CC310 random), with the published primitive vectors and
# the core end to end, run from a shell command on a board with no debugger
# attached - the Pro Micro (promicro_nrf52840/nrf52840/uf2). radiant/tests
# itself does not fit an nRF52840 (175 KB over at verbose asserts), which is
# why this is a separate, small image.
#
# NOT a twister application: there is no testcase.yaml here, so CI's
# `twister -T app/radiant/tests` walks past it. Build it by hand:
#
#   west build -b promicro_nrf52840/nrf52840/uf2 radiant/tests/prov_selftest
#
# The Pro Micro has no button, so the image carries the phase 0 spike's safety
# net (src/safe_nrf52.c): `bootloader` on the shell, a 1200-baud touch, the
# watchdog and a fatal error all end in the UF2 bootloader.
cmake_minimum_required(VERSION 3.20.0)

list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/../..")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_prov_selftest)

target_sources(app PRIVATE
  src/main.c
  src/safe_nrf52.c
  # The RAM storage seam and the radio HAL stand-in the unit tests use: the
  # self-test touches no flash and no radio.
  "${CMAKE_CURRENT_SOURCE_DIR}/../fake_nvm.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../fake_radio.c"
  # Frozen vector set 1 (generated prov_set1_vectors.h), as radiant/tests.
  "${CMAKE_CURRENT_SOURCE_DIR}/../prov_set1_runner.c"
)
target_include_directories(app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
