# SPDX-License-Identifier: Apache-2.0
#
# The smart trainer (port/trainer/) on a CH572. Build: port/ch572/README.md.
# A product passes names from trainer_main.c in TRAINER_DEFINES,
# TRAINER_DEVICE_NUMBER=..., and CH572_RESCUE_USB_MS=0 to run without a PC.

cmake_minimum_required(VERSION 3.20)
project(ch572_trainer C ASM)

set(TRAINER_DEFINES "" CACHE STRING "Overrides, e.g. TRAINER_DEVICE_NUMBER=23199")

get_filename_component(RADIANT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include(${RADIANT_ROOT}/port/baremetal/radiant_baremetal.cmake)
include(${RADIANT_ROOT}/port/ch572/ch572.cmake)

set(APPS ${RADIANT_ROOT}/../apps)
add_executable(ch572_trainer ${RADIANT_ROOT}/port/trainer/trainer_main.c
	${RADIANT_ROOT}/port/app/app_console.c ../ch572_app_board.c
	${APPS}/smart_trainer/src/trainer_cmd.c
	${APPS}/smart_trainer/src/trainer_equip.c
	${APPS}/smart_trainer/src/trainer_inbox.c
	${APPS}/smart_trainer/src/trainer_logic.c
	${APPS}/smart_trainer/src/trainer_sim_model.c
	${APPS}/trainer/src/trainer_model.c
	${RADIANT_ROOT}/src/ble/radiant_ble_ftms_core.c
	${RADIANT_ROOT}/src/ble/radiant_ble_ftms_data.c)
target_include_directories(ch572_trainer PRIVATE ${RADIANT_ROOT}/port/app
	${APPS}/smart_trainer/src ${APPS}/trainer/src)
target_compile_options(ch572_trainer PRIVATE -Wall -Wextra)
# No FPU: the floating-point solver blocks the loop for 30 ms.
target_compile_definitions(ch572_trainer PRIVATE TRAINER_MODEL_INTEGER
	${TRAINER_DEFINES})
radiant_baremetal_add(ch572_trainer NO_NOISE_LOG PROFILES fec
	CONFIG_HEADER ${RADIANT_ROOT}/port/ch572/hr/radiant_config.h)
ch572_image(ch572_trainer)
ch572_radio(ch572_trainer)
