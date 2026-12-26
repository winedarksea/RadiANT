# SPDX-License-Identifier: Apache-2.0
#
# The CH572's bond store (port/ch572/ch572_bond.c) against a model of its flash,
# with the power cut in every write and every erase.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_ch572_bond_tests)

target_sources(app PRIVATE src/main.c)
target_include_directories(app PRIVATE ../../port/ch572 ../../port/ble)
target_compile_definitions(app PRIVATE CH572_BOND_TEST=1 CH572_FLASH_LENT=1)
