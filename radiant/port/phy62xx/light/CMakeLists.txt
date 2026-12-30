# SPDX-License-Identifier: Apache-2.0
#
# A RadiANT bike light on a PHY62xx module (the Ai-Thinker PB-03F): one
# image, no operating system. Build (port/phy62xx/README.md):
#
#   cmake -G Ninja -B build -DPHY62XX_SDK_DIR=<SDK> \
#         -DCMAKE_TOOLCHAIN_FILE=../arm-gcc.cmake radiant/port/phy62xx/light
#   cmake --build build
#
# The light itself is port/light/. A product changes light_config.h there
# (device number, light type, power) and the pins here (light_chip_config.h), or
# passes the same names with -DLIGHT_DEVICE_NUMBER=... in
# LIGHT_DEFINES.

cmake_minimum_required(VERSION 3.20)
project(radiant_light_phy62xx C)

set(LIGHT_DEFINES "" CACHE STRING "Overrides of light_config.h, e.g. LIGHT_DEVICE_NUMBER=23199")

get_filename_component(RADIANT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include(${RADIANT_ROOT}/port/baremetal/radiant_baremetal.cmake)
include(${RADIANT_ROOT}/port/phy62xx/phy62xx.cmake)

add_executable(radiant_light
	${RADIANT_ROOT}/port/light/light_main.c
	light_chip.c
	${RADIANT_ROOT}/port/phy62xx/phy62xx_mem.c
	${RADIANT_ROOT}/port/phy62xx/phy62xx_store.c)
# As in ../trainer/trainer_app.cmake: link-time optimisation would turn its loop
# into a call of itself.
set_source_files_properties(${RADIANT_ROOT}/port/phy62xx/phy62xx_mem.c PROPERTIES
	COMPILE_OPTIONS "-fno-lto;-fno-builtin;-fno-tree-loop-distribute-patterns")
target_include_directories(radiant_light PRIVATE
	${CMAKE_CURRENT_LIST_DIR}
	${RADIANT_ROOT}/port/light
	# apps/bike_light's pattern clock, dimming, button and tick order, shared.
	${RADIANT_ROOT}/../apps/bike_light/src)
target_compile_definitions(radiant_light PRIVATE ${LIGHT_DEFINES})
# Smaller with GCC 14.3: 600 B without forwprop, 200 B without the next two, and
# 150 to 280 B without the last three (without them the lights with group sync
# leave less than 2 KB of stack, and do not link).
target_compile_options(radiant_light PRIVATE -Wall -fno-tree-forwprop -fno-tree-loop-im
	-fno-tree-switch-conversion -fno-move-loop-invariants -fno-jump-tables
	-fno-tree-tail-merge)
radiant_baremetal_add(radiant_light NO_NOISE_LOG PROFILES light
	CONFIG_HEADER ${CMAKE_CURRENT_LIST_DIR}/radiant_config.h)
phy62xx_image(radiant_light)
phy62xx_stage2()
