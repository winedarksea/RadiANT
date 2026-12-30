# SPDX-License-Identifier: Apache-2.0
#
# The smart trainer (port/trainer/) on a PHY62xx module over Bluetooth only (FTMS):
# no RadiANT in it. Run for an hour on one bench, from RAM (2026-12-30). No
# pairing: any app may connect and control it (port/phy62xx/README.md).

cmake_minimum_required(VERSION 3.20)
project(phy62xx_trainer_ble C)

set(TRAINER_DEFINES "" CACHE STRING "Overrides, e.g. TRAINER_DEVICE_NUMBER=23199")

get_filename_component(RADIANT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include(${RADIANT_ROOT}/port/phy62xx/phy62xx.cmake)
include(${RADIANT_ROOT}/port/phy62xx/trainer/trainer_app.cmake)

add_executable(phy62xx_trainer_ble ${RADIANT_ROOT}/port/trainer/trainer_ble.c
	${RADIANT_ROOT}/port/ble/ble_att.c ${RADIANT_ROOT}/port/ble/ble_conn.c
	${RADIANT_ROOT}/port/ble/ble_ftms.c ../ble/ble_link.c ../ble/ble_radio.c
	${RADIANT_ROOT}/src/ble/radiant_ctrl_arbiter.c)
phy62xx_trainer_app(phy62xx_trainer_ble)
target_include_directories(phy62xx_trainer_ble BEFORE PRIVATE
	${RADIANT_ROOT}/port/baremetal/include ${RADIANT_ROOT}/include ../ble
	${RADIANT_ROOT}/port/ble ..)
target_compile_options(phy62xx_trainer_ble PRIVATE
	"SHELL:-include ${CMAKE_CURRENT_LIST_DIR}/../trainer/radiant_config.h")
# The radio runs from its interrupts, so the model's tick waits for nothing.
target_compile_definitions(phy62xx_trainer_ble PRIVATE TRAINER_BLE=1 TRAINER_ANT=0
	TRAINER_MODEL_US=0u)
phy62xx_image(phy62xx_trainer_ble NO_RADIANT)
phy62xx_stage2()
