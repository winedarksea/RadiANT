# SPDX-License-Identifier: Apache-2.0
#
# The heart-rate node's channel owner and off-body standby (src/hrm_standby.c),
# under test. Kernel-free like the publish snapshot: the image is ztest plus
# that one production file, compiled unmodified, and time is a variable the
# test advances.
#
# CI discovers it because .github/workflows/ci.yml's ztest job passes
# `-T app/apps/hrm_ble/tests`, which walks subdirectories.
#
# On Windows there is no native_sim (no host C compiler); use
# scripts\run_ztest_hw.ps1 -App apps\hrm_ble\tests\standby on a DK.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(hrm_standby_test)

target_sources(app PRIVATE
  src/main.c
  ../../src/hrm_standby.c
)
target_include_directories(app PRIVATE ../../src)
