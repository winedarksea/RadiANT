# SPDX-License-Identifier: Apache-2.0
#
# When a held sw0 becomes a factory reset (src/factory_reset_hold.h), under
# test. The header is pure arithmetic: the button, the work item and the wipe
# stay in src/self_channels.c and src/factory_reset.c.
#
# On Windows there is no native_sim; use
#   scripts\run_ztest_hw.ps1 -App apps\dongle_thread\tests\factory_reset_hold
# on a DK.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(factory_reset_hold_test)

target_sources(app PRIVATE src/main.c)
target_include_directories(app PRIVATE ../../src)
