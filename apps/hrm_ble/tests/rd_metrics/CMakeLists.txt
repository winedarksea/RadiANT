# SPDX-License-Identifier: Apache-2.0
#
# The HR-RD strap's reading-to-wire conversion and step integrator
# (src/hrm_rd_metrics.c), under test. Kernel-free: ztest plus that one
# production file, compiled unmodified.
#
# On Windows there is no native_sim (no host C compiler); use
# scripts\run_ztest_hw.ps1 -App apps\hrm_ble\tests\rd_metrics on a DK.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(hrm_rd_metrics_test)

target_sources(app PRIVATE
  src/main.c
  ../../src/hrm_rd_metrics.c
)
target_include_directories(app PRIVATE ../../src ../../../../radiant/include)
