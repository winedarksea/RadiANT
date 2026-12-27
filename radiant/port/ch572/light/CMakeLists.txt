# SPDX-License-Identifier: Apache-2.0
#
# The bike light (port/light/) on a CH572. Build: port/ch572/README.md. A
# product changes port/light/light_config.h (device number, light type, power)
# and the pins here (light_chip_config.h), or passes the same names in
# LIGHT_DEFINES. A light that runs without a PC also needs
# CH572_RESCUE_USB_MS=0 there: a bench image goes to the loader after 20 s
# without USB.

cmake_minimum_required(VERSION 3.20)
project(ch572_light C ASM)

set(LIGHT_DEFINES "" CACHE STRING "Overrides of light_config.h, e.g. LIGHT_DEVICE_NUMBER=23199")

get_filename_component(RADIANT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include(${RADIANT_ROOT}/port/baremetal/radiant_baremetal.cmake)
include(${RADIANT_ROOT}/port/ch572/ch572.cmake)

add_executable(ch572_light
	${RADIANT_ROOT}/port/light/light_main.c
	light_chip.c
	${RADIANT_ROOT}/port/ch572/ch572_flash.c
	${RADIANT_ROOT}/port/ch572/ch572_id.c
	${RADIANT_ROOT}/port/ch572/ch572_store.c)
target_include_directories(ch572_light PRIVATE
	${CMAKE_CURRENT_LIST_DIR}
	${RADIANT_ROOT}/port/light
	# apps/bike_light's pattern clock, dimming, button and tick order, shared.
	${RADIANT_ROOT}/../apps/bike_light/src)
target_compile_options(ch572_light PRIVATE -Wall)
target_compile_definitions(ch572_light PRIVATE ${LIGHT_DEFINES})
radiant_baremetal_add(ch572_light NO_NOISE_LOG PROFILES light
	CONFIG_HEADER ${CMAKE_CURRENT_LIST_DIR}/radiant_config.h)
ch572_image(ch572_light)
ch572_radio(ch572_light)
