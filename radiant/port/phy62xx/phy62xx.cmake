# SPDX-License-Identifier: Apache-2.0
#
# The PHY62xx platform for a bare-metal RadiANT image: the radio backend,
# the board start-up, the vendor's SDK for its headers and two of its files,
# and the link (port/phy62xx/README.md).
#
#   include(<radiant>/port/phy62xx/phy62xx.cmake)
#   phy62xx_image(my_image [NO_RADIANT])
#
# NO_RADIANT: another radio, so without RadiANT's backend.
#
# -DPHY62XX_ROM_RAM=ON puts zeroed data in 3,108 bytes of RAM that only the
# ROM's Bluetooth link layer uses (README.md, "RAM"). An image can then call
# only the ROM functions listed below: any other is an undefined reference.
#
# The SDK is not in this repository and is never copied into it: the
# PHY62xx SDK is the vendor's, under its own licence. Point at a copy:
#
#   cmake -DPHY62XX_SDK_DIR=<.../bthome_phy6222/SDK> ...
#
# (pvvx/THB2's bthome_phy6222/SDK is the copy this was built against.)

get_filename_component(PHY62XX_PORT_DIR "${CMAKE_CURRENT_LIST_DIR}" ABSOLUTE)

set(PHY62XX_SDK_DIR "$ENV{PHY62XX_SDK_DIR}" CACHE PATH "The PHY62xx SDK (its misc/, components/, lib/)")
if(NOT PHY62XX_SDK_DIR OR NOT EXISTS "${PHY62XX_SDK_DIR}/misc/bb_rom_sym_m0.gcc")
	message(FATAL_ERROR "Set PHY62XX_SDK_DIR to the PHY62xx SDK (the folder with misc/, components/ and lib/)")
endif()

# The ROM's functions and data: the SDK's symbol list, each as PROVIDE(), so
# the link only names those this image uses and does not define itself.
set(PHY62XX_ROM_LD "${CMAKE_BINARY_DIR}/phy62xx_rom.ld")
file(STRINGS "${PHY62XX_SDK_DIR}/misc/bb_rom_sym_m0.gcc" _rom_lines)
set(_rom_out "/* Generated from the SDK's misc/bb_rom_sym_m0.gcc. */\n")
set(_rom_few "${_rom_out}")
# What an image with PHY62XX_ROM_RAM may use: no link layer function. Those in the SDK's
# source (ll_hw_drv.c) keep nothing in RAM but g_pmCounters. The others have no
# source there; the bench check is README.md's. The ROM's variables below
# 0x1fff0b84 stay the ROM's.
set(PHY62XX_ROM_RAM_FUNCTIONS "^(ll_hw_(clr_irq|get_anchor|get_irq_status|read_rfifo_pplus|rst_rfifo|rst_tfifo|set_crc_fmt|set_irq|set_rx_timeout|set_rx_timeout_1st|set_srx|set_stx|set_timing|set_trx_settle|trigger|tx2rx_timing_config|write_tfifo)|bit_to_byte|zigbee_crc16_gen|clk_init|clk_get_pclk|gpio_write|read_current_fine_time|set_timer|spif_config|WaitRTCCount|mem(cpy|set|cmp)|__aeabi_.*)$")
foreach(l ${_rom_lines})
	if(l MATCHES "^[ \t]*([A-Za-z_][A-Za-z0-9_]*)[ \t]*=[ \t]*(0x[0-9a-fA-F]+)[ \t]*;")
		set(_name "${CMAKE_MATCH_1}")
		set(_line "PROVIDE(${_name} = ${CMAKE_MATCH_2});\n")
		math(EXPR _at "${CMAKE_MATCH_2}")
		string(APPEND _rom_out "${_line}")
		# 536808324 is 0x1fff0b84.
		if(_name MATCHES "${PHY62XX_ROM_RAM_FUNCTIONS}" OR
		   (_at GREATER_EQUAL 536805376 AND _at LESS 536808324))
			string(APPEND _rom_few "${_line}")
		endif()
	endif()
endforeach()
file(WRITE "${PHY62XX_ROM_LD}" "${_rom_out}")
set(PHY62XX_ROM_FEW_LD "${CMAKE_BINARY_DIR}/phy62xx_rom_few.ld")
file(WRITE "${PHY62XX_ROM_FEW_LD}" "${_rom_few}")

set(PHY62XX_ROM_RAM OFF CACHE STRING
	"Zeroed data in RAM the ROM's Bluetooth link layer would use: OFF, ON, or CHECK to only count the blocks that change there (the light's console, c)")
if(NOT PHY62XX_ROM_RAM MATCHES "^(OFF|ON|CHECK)$")
	message(FATAL_ERROR "PHY62XX_ROM_RAM is OFF, ON or CHECK, not '${PHY62XX_ROM_RAM}'")
endif()

function(phy62xx_image target)
	set(_rom_ld "${PHY62XX_ROM_LD}")
	if(PHY62XX_ROM_RAM STREQUAL "CHECK")
		set(_rom_ld "${PHY62XX_ROM_FEW_LD}")
		target_compile_definitions(${target} PRIVATE PHY62XX_ROM_RAM_CHECK=1)
	elseif(PHY62XX_ROM_RAM)
		set(_rom_ld "${PHY62XX_ROM_FEW_LD}")
		target_compile_definitions(${target} PRIVATE PHY62XX_ROM_RAM_USED=1)
		# Each variable in a section of its own, to be placed in the parts.
		target_link_options(${target} PRIVATE -fdata-sections -Wl,--defsym=PHY62XX_ROM_RAM=1
			-Wl,--enable-non-contiguous-regions)
	endif()
	set(_frag "${CMAKE_BINARY_DIR}/phy62xx_ld/phy62xx_rom_ram.ld")
	if(PHY62XX_ROM_RAM STREQUAL "ON")
		configure_file(${PHY62XX_PORT_DIR}/phy62xx_rom_ram.ld.in "${_frag}" COPYONLY)
	else()
		file(CONFIGURE OUTPUT "${_frag}" CONTENT
			"_sbss_rom1 = 0; _ebss_rom1 = 0; _sbss_rom2 = 0; _ebss_rom2 = 0;\n")
	endif()
	cmake_parse_arguments(PI "NO_RADIANT" "" "" ${ARGN})
	if(NOT PI_NO_RADIANT)
		target_sources(${target} PRIVATE ${PHY62XX_PORT_DIR}/radiant_radio_phy62xx.c)
	endif()
	target_sources(${target} PRIVATE
		${PHY62XX_PORT_DIR}/phy62xx_board.c
		${PHY62XX_PORT_DIR}/phy62xx_clock.c
		${PHY62XX_PORT_DIR}/phy62xx_rf.c
		# The vendor's radio set-up, compiled from the SDK, not copied.
		${PHY62XX_SDK_DIR}/lib/ble_controller/rf_phy_driver.c)
	set_source_files_properties(${PHY62XX_SDK_DIR}/lib/ble_controller/rf_phy_driver.c
		PROPERTIES COMPILE_OPTIONS "-w")

	file(GLOB_RECURSE _hdrs LIST_DIRECTORIES false "${PHY62XX_SDK_DIR}/components/*.h")
	set(_dirs "")
	foreach(h ${_hdrs})
		get_filename_component(d "${h}" DIRECTORY)
		list(APPEND _dirs "${d}")
	endforeach()
	list(REMOVE_DUPLICATES _dirs)
	# Ours first: sdk_config/config.h answers the SDK's #include "config.h".
	target_include_directories(${target} PRIVATE
		${PHY62XX_PORT_DIR}
		${PHY62XX_PORT_DIR}/sdk_config
		${PHY62XX_SDK_DIR}/misc
		${PHY62XX_SDK_DIR}/misc/CMSIS/include
		${PHY62XX_SDK_DIR}/misc/CMSIS/device/phyplus
		${PHY62XX_SDK_DIR}/lib/ble_controller
		${_dirs})
	target_compile_definitions(${target} PRIVATE
		__GCC ARMCM0 PHY_MCU_TYPE=MCU_BUMBEE_M0 CFG_SLEEP_MODE=PWR_MODE_NO_SLEEP
		DEBUG_INFO=0 HOST_CONFIG=4 MAX_NUM_LL_CONN=1)
	# Link-time optimisation: the whole image runs from SRAM, and a light
	# fits there only with it (about 54.5 of 57 KB; 60.6 KB without).
	target_compile_options(${target} PRIVATE
		-mcpu=cortex-m0 -mthumb -Os -g -std=gnu11 -funsigned-char -flto
		-ffunction-sections -fdata-sections -fms-extensions -fno-strict-aliasing)
	target_link_options(${target} PRIVATE
		-mcpu=cortex-m0 -mthumb -Os -flto -flto-partition=one
		-nostartfiles -nostdlib -Wl,--gc-sections
		-L${PHY62XX_PORT_DIR}/loader -L${CMAKE_BINARY_DIR}/phy62xx_ld
		-T${PHY62XX_PORT_DIR}/phy62xx.ld -Wl,-Map=$<TARGET_FILE:${target}>.map
		-Wl,--print-memory-usage ${_rom_ld})
	target_link_libraries(${target} PRIVATE gcc)
	set_target_properties(${target} PROPERTIES SUFFIX ".elf"
		LINK_DEPENDS "${PHY62XX_PORT_DIR}/phy62xx.ld;${PHY62XX_PORT_DIR}/loader/phy62xx_loader.ld")
	add_custom_command(TARGET ${target} POST_BUILD
		COMMAND ${CMAKE_OBJCOPY} -O ihex $<TARGET_FILE:${target}> $<TARGET_FILE_DIR:${target}>/${target}.hex
		COMMAND ${CMAKE_SIZE} $<TARGET_FILE:${target}>
		VERBATIM)
endfunction()

# The RAM loader's stage 2 (loader/README.md): phy62xx_stage2.bin, which an
# image's console `L` takes into the loader window and `J` starts.
function(phy62xx_stage2)
	add_executable(phy62xx_stage2 ${PHY62XX_PORT_DIR}/loader/stage2.c)
	target_include_directories(phy62xx_stage2 PRIVATE
		${PHY62XX_PORT_DIR}/sdk_config
		${PHY62XX_SDK_DIR}/components/inc
		${PHY62XX_SDK_DIR}/components/arch/cm0
		${PHY62XX_SDK_DIR}/misc
		${PHY62XX_SDK_DIR}/misc/CMSIS/include
		${PHY62XX_SDK_DIR}/misc/CMSIS/device/phyplus)
	target_compile_definitions(phy62xx_stage2 PRIVATE __GCC ARMCM0 PHY_MCU_TYPE=MCU_BUMBEE_M0)
	target_compile_options(phy62xx_stage2 PRIVATE
		-mcpu=cortex-m0 -mthumb -Os -g -std=gnu11 -ffreestanding -Wall
		-ffunction-sections -fms-extensions)
	target_link_options(phy62xx_stage2 PRIVATE
		-mcpu=cortex-m0 -mthumb -nostartfiles -nostdlib -Wl,--gc-sections
		-L${PHY62XX_PORT_DIR}/loader -T${PHY62XX_PORT_DIR}/loader/stage2.ld
		-Wl,-Map=$<TARGET_FILE:phy62xx_stage2>.map -Wl,--print-memory-usage)
	set_target_properties(phy62xx_stage2 PROPERTIES SUFFIX ".elf"
		LINK_DEPENDS "${PHY62XX_PORT_DIR}/loader/stage2.ld;${PHY62XX_PORT_DIR}/loader/phy62xx_loader.ld")
	add_custom_command(TARGET phy62xx_stage2 POST_BUILD
		COMMAND ${CMAKE_OBJCOPY} -O binary -j .text $<TARGET_FILE:phy62xx_stage2>
			$<TARGET_FILE_DIR:phy62xx_stage2>/phy62xx_stage2.bin
		VERBATIM)
endfunction()
