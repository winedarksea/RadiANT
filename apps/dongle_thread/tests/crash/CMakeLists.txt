# SPDX-License-Identifier: Apache-2.0
#
# apps/dongle_thread/tests/crash - apps/common/app_restart.c as a dongle builds
# it (no shell, no watchdog, no thread names) on native_sim.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(dongle_thread_crash_tests)

set(REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../../..")
# main.c includes app_restart.c itself, to stand in for sys_reboot().
target_sources(app PRIVATE src/main.c
  "${REPO}/apps/common/restart_record.c"
  "${REPO}/apps/common/ant_reset_cause.c")
target_include_directories(app PRIVATE
  "${REPO}/apps/common" "${REPO}/radiant/include")
# Symbols of Kconfig trees that native_sim does not have.
target_compile_definitions(app PRIVATE
  CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL=1 CONFIG_BT_CTLR_ASSERT_HANDLER=1)
