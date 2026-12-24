# SPDX-License-Identifier: Apache-2.0
#
# apps/remote/tests/btn - which presses of a lever's buttons are inputs, and which
# holds pair or forget (src/rm_btn.c, ../common/eq_hold.c), kernel-free on
# native_sim. Reached by the ztest job's `-T app/apps/remote/tests`.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remote_btn_tests)

target_sources(app PRIVATE
  src/main.c
  ../../src/rm_btn.c
  ../../../common/eq_hold.c
)
target_include_directories(app PRIVATE ../../src ../../../common)
