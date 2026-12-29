# SPDX-License-Identifier: Apache-2.0
#
# The PHY62xx RAM loader's stage 2 (port/phy62xx/loader/stage2_core.h) with its
# line, its clock and its RAM played by the test. tools/test_phy62xx_ramload.py
# has the host's side.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_phy62xx_loader_tests)

target_sources(app PRIVATE src/main.c)
target_include_directories(app PRIVATE ../../port/phy62xx/loader)
