# SPDX-License-Identifier: Apache-2.0
#
# The PHY62xx port's flash writer (port/phy62xx/phy62xx_store.c) against a
# model of the flash controller and the whole flash. The test includes the
# source, to put garbage into its state as well as into its arguments.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_phy62xx_store_tests)

target_sources(app PRIVATE src/main.c)
target_include_directories(app PRIVATE ../../port/phy62xx)
