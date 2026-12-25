# SPDX-License-Identifier: Apache-2.0
#
# The CH572 port's flash writer (port/ch572/ch572_store.c) against a
# model of the whole flash. The test includes the
# source, to put garbage into its state as well as into its arguments.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_ch572_store_tests)

target_sources(app PRIVATE src/main.c)
target_include_directories(app PRIVATE ../../port/ch572)
