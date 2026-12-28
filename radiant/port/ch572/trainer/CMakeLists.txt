# SPDX-License-Identifier: Apache-2.0
#
# The smart trainer (port/trainer/) on a CH572. Build: port/ch572/README.md.
# A product passes names from trainer_main.c in TRAINER_DEFINES,
# TRAINER_DEVICE_NUMBER=..., and CH572_RESCUE_USB_MS=0 to run without a PC.

cmake_minimum_required(VERSION 3.20)
project(ch572_trainer C ASM)

option(TRAINER_BLE "FTMS over Bluetooth beside FE-C" ON)
set(TRAINER_DEFINES "" CACHE STRING "Overrides, e.g. TRAINER_DEVICE_NUMBER=23199")

get_filename_component(RADIANT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include(${RADIANT_ROOT}/port/baremetal/radiant_baremetal.cmake)
option(BLE_SECURITY "Pairing and encryption, for clients that want them" ON)
# Empty: a new app may pair at any time. For the development board only, which has
# no button to use; a product names its button's pin.
set(BLE_PAIR_BUTTON "" CACHE STRING "Pairing button to ground, e.g. 5 for PA5")
# The button needs it: a hold of 15 s erases every pairing, and only the light warns.
set(BLE_PAIR_LIGHT "" CACHE STRING "The pairing button's light, e.g. 4 for PA4")
option(BLE_PAIR_LIGHT_ACTIVE_LOW "That light is on when its pin is low" ON)
if(NOT BLE_PAIR_LIGHT STREQUAL "" AND BLE_PAIR_BUTTON STREQUAL "")
	message(FATAL_ERROR "BLE_PAIR_LIGHT shows what BLE_PAIR_BUTTON does: name both")
endif()
if(NOT BLE_PAIR_BUTTON STREQUAL "")
	if(NOT BLE_PAIR_BUTTON MATCHES "^[0-9]+$")
		message(FATAL_ERROR "BLE_PAIR_BUTTON: a number, 5 for PA5")
	endif()
	if(NOT BLE_PAIR_LIGHT MATCHES "^[0-9]+$")
		message(FATAL_ERROR "BLE_PAIR_BUTTON needs BLE_PAIR_LIGHT, the pin of a light, "
			"4 for PA4: nothing else warns before a hold of 15 s erases every pairing")
	endif()
	if(NOT TRAINER_BLE OR NOT BLE_SECURITY)
		message(FATAL_ERROR "BLE_PAIR_BUTTON does nothing in this build: without "
			"TRAINER_BLE and BLE_SECURITY no app can pair, so there is nothing to "
			"refuse, and with TRAINER_BLE any app can control the trainer")
	endif()
endif()
if(TRAINER_BLE)
	# A BLE answer is due 150 us after the packet: no room for flash.
	set(CH572_RF_IN_SRAM ON)
	set(CH572_BONDS ${BLE_SECURITY})
endif()
if(TRAINER_BLE AND BLE_SECURITY AND BLE_PAIR_BUTTON STREQUAL "")
	message(WARNING "No BLE_PAIR_BUTTON: any app in range may pair at any time. "
		"For the development board only; a product names its button's pin.")
endif()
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
	${APPS}/trainer/src/trainer_erg.c
	${RADIANT_ROOT}/src/ble/radiant_ble_ftms_core.c
	${RADIANT_ROOT}/src/ble/radiant_ble_ftms_data.c)
target_include_directories(ch572_trainer PRIVATE ${RADIANT_ROOT}/port/app
	${APPS}/smart_trainer/src ${APPS}/trainer/src)
target_compile_options(ch572_trainer PRIVATE -Wall -Wextra)
# No FPU: the floating-point solver blocks the loop for 30 ms.
target_compile_definitions(ch572_trainer PRIVATE TRAINER_MODEL_INTEGER
	${TRAINER_DEFINES})
if(TRAINER_BLE)
	target_sources(ch572_trainer PRIVATE ${RADIANT_ROOT}/port/trainer/trainer_ble.c
		${RADIANT_ROOT}/port/ble/ble_att.c ${RADIANT_ROOT}/port/ble/ble_conn.c
		${RADIANT_ROOT}/port/ble/ble_ftms.c ../ble_link.c
		${RADIANT_ROOT}/src/ble/radiant_ctrl_arbiter.c)
	target_include_directories(ch572_trainer PRIVATE ${RADIANT_ROOT}/port/ble)
	# RadiANT's replies can wait for flash, BLE's cannot.
	target_compile_definitions(ch572_trainer PRIVATE TRAINER_BLE=1 CH572_RADIO_GUEST=1 RS_FAST=)
	if(BLE_SECURITY)
		target_sources(ch572_trainer PRIVATE ../../ble/ble_crypto.c ../../ble/ble_rand.c
			../../ble/ble_smp.c ../ch572_bond.c ../ch572_flash.c ../ch572_noise.c)
		target_compile_definitions(ch572_trainer PRIVATE BLE_SECURITY=1 CH572_FLASH_LENT=1
			CH572_USB_RX_RING=64u)
	endif()
	if(NOT BLE_PAIR_BUTTON STREQUAL "")
		target_sources(ch572_trainer PRIVATE ../../ble/ble_pair.c ${APPS}/common/eq_hold.c)
		target_include_directories(ch572_trainer PRIVATE ${APPS}/common)
		target_compile_definitions(ch572_trainer PRIVATE BLE_PAIR_BUTTON=${BLE_PAIR_BUTTON}
			BLE_PAIR_LIGHT=${BLE_PAIR_LIGHT}
			BLE_PAIR_LIGHT_ACTIVE_LOW=$<BOOL:${BLE_PAIR_LIGHT_ACTIVE_LOW}>)
	endif()
	option(BLE_TRACE "Keep the last radio events, and stop at a misplaced packet" OFF)
	if(BLE_TRACE)
		target_compile_definitions(ch572_trainer PRIVATE BLE_TRACE=1)
		target_link_options(ch572_trainer PRIVATE -Wl,--defsym=CH572_STACK_MIN=1400)
	else()
		target_link_options(ch572_trainer PRIVATE -Wl,--defsym=CH572_STACK_MIN=1500)
	endif()
endif()
radiant_baremetal_add(ch572_trainer NO_NOISE_LOG PROFILES fec
	CONFIG_HEADER ${RADIANT_ROOT}/port/ch572/hr/radiant_config.h)
ch572_image(ch572_trainer)
ch572_radio(ch572_trainer)
