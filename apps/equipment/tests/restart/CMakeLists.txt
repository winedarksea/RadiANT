# SPDX-License-Identifier: Apache-2.0
#
# apps/equipment/tests/restart - apps/common/restart_record.c on native_sim:
# what a crash leaves behind, the wait after repeated ones, and when the
# watchdog may be fed. Reached by the ztest job's `-T app/apps/equipment/tests`.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(equipment_restart_tests)

target_sources(app PRIVATE src/main.c ../../../common/restart_record.c)
target_include_directories(app PRIVATE ../../../common)
