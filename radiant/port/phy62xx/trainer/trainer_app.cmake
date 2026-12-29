# SPDX-License-Identifier: Apache-2.0
#
# What the two trainer images have in common, trainer/ (ANT+) and trainer_ble/
# (Bluetooth): the trainer itself, the console and the chip's board.

function(phy62xx_trainer_app target)
	set(apps ${RADIANT_ROOT}/../apps)
	target_sources(${target} PRIVATE
		${RADIANT_ROOT}/port/trainer/trainer_main.c
		${RADIANT_ROOT}/port/app/app_console.c
		${RADIANT_ROOT}/port/phy62xx/phy62xx_app_board.c
		${RADIANT_ROOT}/port/phy62xx/phy62xx_mem.c
		${apps}/smart_trainer/src/trainer_cmd.c
		${apps}/smart_trainer/src/trainer_equip.c
		${apps}/smart_trainer/src/trainer_inbox.c
		${apps}/smart_trainer/src/trainer_logic.c
		${apps}/smart_trainer/src/trainer_sim_model.c
		${apps}/trainer/src/trainer_model.c
		${apps}/trainer/src/trainer_erg.c
		${RADIANT_ROOT}/src/ble/radiant_ble_ftms_core.c
		${RADIANT_ROOT}/src/ble/radiant_ble_ftms_data.c)
	target_include_directories(${target} PRIVATE ${RADIANT_ROOT}/port/app
		${apps}/smart_trainer/src ${apps}/trainer/src)
	target_compile_options(${target} PRIVATE -Wall)
	# No FPU: the model in integers. The status is two long lines.
	target_compile_definitions(${target} PRIVATE TRAINER_MODEL_INTEGER
		APP_CONSOLE_OWN_RADIO=1 PHY62XX_UART_TX_RING=1024u
		# loader/ramload.py asks again every second.
		TRAINER_CONSOLE_WAIT_MS=1500u ${TRAINER_DEFINES})
endfunction()
# Link-time optimisation would turn its loop into a call of itself.
set_source_files_properties(${RADIANT_ROOT}/port/phy62xx/phy62xx_mem.c PROPERTIES
	COMPILE_OPTIONS "-fno-lto;-fno-builtin;-fno-tree-loop-distribute-patterns")
