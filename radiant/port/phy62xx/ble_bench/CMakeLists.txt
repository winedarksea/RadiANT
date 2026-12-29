# SPDX-License-Identifier: Apache-2.0
#
# ble_bench on a PHY62xx module: how long after a packet its radio answers
# (README.md here). Not a product image: it is loaded into RAM.

cmake_minimum_required(VERSION 3.20)
project(phy62xx_ble_bench C)

get_filename_component(RADIANT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include(${RADIANT_ROOT}/port/phy62xx/phy62xx.cmake)

# The trainer's model is this image's load (console U 1).
set(APPS ${RADIANT_ROOT}/../apps)
add_executable(ble_bench main.c ../ble/ble_radio.c ../phy62xx_app_board.c ../phy62xx_mem.c
	${RADIANT_ROOT}/port/app/app_console.c
	${APPS}/smart_trainer/src/trainer_sim_model.c
	${APPS}/trainer/src/trainer_model.c ${APPS}/trainer/src/trainer_erg.c)
# As in ../trainer/trainer_app.cmake: link-time optimisation would turn its loop
# into a call of itself.
set_source_files_properties(../phy62xx_mem.c PROPERTIES
	COMPILE_OPTIONS "-fno-lto;-fno-builtin;-fno-tree-loop-distribute-patterns")
target_include_directories(ble_bench BEFORE PRIVATE
	${RADIANT_ROOT}/port/baremetal/include ${RADIANT_ROOT}/include ../ble ..
	${RADIANT_ROOT}/port/app ${APPS}/smart_trainer/src ${APPS}/trainer/src)
target_compile_options(ble_bench PRIVATE -Wall
	"SHELL:-include ${CMAKE_CURRENT_LIST_DIR}/../trainer/radiant_config.h")
target_compile_definitions(ble_bench PRIVATE APP_CONSOLE_OWN_RADIO=1 BLE_RADIO_BENCH=1
	TRAINER_MODEL_INTEGER)
phy62xx_image(ble_bench NO_RADIANT)
phy62xx_stage2()
