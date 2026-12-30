# SPDX-License-Identifier: Apache-2.0
#
# The shared engine for simple radios (port/baremetal/radiant_radio_simple.c)
# against a fake chip and a fake clock. The test includes the source, to reset
# its state between cases.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_radio_simple_tests)

# test_stack.c: the bare-metal ports' look at the end of their stack.
target_sources(app PRIVATE src/main.c src/test_stack.c)
# src holds the fake chip's radiant_radio_simple_chip.h.
target_include_directories(app PRIVATE
	src
	../../include
	../../port/baremetal)
# radiant_port.h and radiant_radio_simple.h. After every other directory: the
# same one holds the bare-metal build's stand-ins for Zephyr's headers.
target_compile_options(app PRIVATE
	-idirafter ${CMAKE_CURRENT_SOURCE_DIR}/../../port/baremetal/include)
