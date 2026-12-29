# SPDX-License-Identifier: Apache-2.0
#
# The CH572 platform for a bare-metal image: start-up, board, USB console and
# the link (port/ch572/README.md).
#
#   include(<radiant>/port/ch572/ch572.cmake)
#   ch572_image(my_image)          # an app, for the resident loader
#   ch572_image(my_image LOADER)   # the resident loader itself
#   ch572_radio(my_image)          # RadiANT's radio backend, and WCH's library
#
# WCH's SDK (its register headers) is not in this repository and never copied
# into it. Point at a copy, the EVT folder of https://github.com/openwch/ch570:
#
#   cmake -DCH572_SDK_DIR=<.../ch570/EVT> ...

get_filename_component(CH572_PORT_DIR "${CMAKE_CURRENT_LIST_DIR}" ABSOLUTE)

set(CH572_SDK_DIR "$ENV{CH572_SDK_DIR}" CACHE PATH "WCH's CH572 SDK (its EXAM/)")
set(_ch572_src "${CH572_SDK_DIR}/EXAM/SRC")
if(NOT CH572_SDK_DIR OR NOT EXISTS "${_ch572_src}/StdPeriphDriver/inc/CH572SFR.h")
	message(FATAL_ERROR "Set CH572_SDK_DIR to WCH's CH572 SDK (the EVT folder, with EXAM/)")
endif()

function(ch572_image target)
	cmake_parse_arguments(A "LOADER" "" "" ${ARGN})
	if(A_LOADER)
		set(_layout -Wl,--defsym=CH572_FLASH_BASE=0 -Wl,--defsym=CH572_FLASH_LEN=0x2000)
		target_compile_definitions(${target} PRIVATE CH572_IS_LOADER)
	else()
		# CH572_BONDS: two sectors less, for ch572_bond.c.
		set(_len 0x39000)
		if(CH572_BONDS)
			set(_len 0x37000)
		endif()
		set(_layout -Wl,--defsym=CH572_FLASH_BASE=0x2000 -Wl,--defsym=CH572_FLASH_LEN=${_len})
	endif()
	target_sources(${target} PRIVATE
		${CH572_PORT_DIR}/ch572_start.S
		${CH572_PORT_DIR}/ch572_board.c
		${CH572_PORT_DIR}/ch572_usb.c
		${CH572_PORT_DIR}/../baremetal/radiant_port_fmt.c)
	target_include_directories(${target} PRIVATE
		${CH572_PORT_DIR}
		${CH572_PORT_DIR}/../baremetal/include)
	target_include_directories(${target} SYSTEM PRIVATE
		${_ch572_src}/StdPeriphDriver/inc
		${_ch572_src}/RVMSIS)
	# CH572_RF_IN_SRAM: all of the radio library's fast code in SRAM, 1.6 KB
	# more, for an image that must turn round faster than ANT asks.
	set(_ld ${CH572_PORT_DIR}/ch572.ld)
	if(CH572_RF_IN_SRAM)
		file(READ ${_ld} _script)
		string(REPLACE "*libCH57xRF.a:rf_ip.o(.highcode)" "" _script "${_script}")
		set(_ld ${CMAKE_CURRENT_BINARY_DIR}/ch572.ld)
		file(WRITE ${_ld} "${_script}")
	endif()
	# INT_SOFT: the SDK's plain interrupt attribute, for a mainline GCC.
	target_compile_definitions(${target} PRIVATE INT_SOFT FREQ_SYS=100000000)
	# RV32IMBC (datasheet); the core has no atomics, so not rv32imac.
	set(_arch -march=rv32imc_zicsr_zifencei_zba_zbb_zbc_zbs -mabi=ilp32)
	target_compile_options(${target} PRIVATE
		${_arch} -Os -g -ffunction-sections -fdata-sections -fno-strict-aliasing
		$<$<COMPILE_LANGUAGE:C>:-std=gnu11>)
	target_link_options(${target} PRIVATE
		${_arch} ${_layout} -Os -nostartfiles -Wl,--gc-sections
		-T${_ld} -Wl,-Map=$<TARGET_FILE:${target}>.map
		-Wl,--print-memory-usage)
	set_target_properties(${target} PROPERTIES SUFFIX ".elf"
		LINK_DEPENDS "${CH572_PORT_DIR}/ch572.ld")
	add_custom_command(TARGET ${target} POST_BUILD
		COMMAND ${CMAKE_OBJCOPY} -O ihex $<TARGET_FILE:${target}> $<TARGET_FILE_DIR:${target}>/${target}.hex
		COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${target}> $<TARGET_FILE_DIR:${target}>/${target}.bin
		COMMAND ${CMAKE_SIZE} $<TARGET_FILE:${target}>
		VERBATIM)
endfunction()

# RadiANT's radio backend. Call it after radiant_baremetal_add(). WCH's radio
# library is linked from the SDK; it brings about 3 KB that runs from SRAM.
function(ch572_radio target)
	target_sources(${target} PRIVATE
		${CH572_PORT_DIR}/ch572_mem.c
		${CH572_PORT_DIR}/ch572_port.c
		${CH572_PORT_DIR}/ch572_profile.c
		${CH572_PORT_DIR}/radiant_radio_ch572.c
		${CH572_PORT_DIR}/../baremetal/radiant_radio_simple.c)
	# The transmit modulation index (radiant_ch572.h): 0 is 0.5, 2 is 0.3125.
	set(CH572_MOD_INDEX "" CACHE STRING "Transmit modulation index code, 0-3")
	if(NOT CH572_MOD_INDEX STREQUAL "")
		target_compile_definitions(${target} PRIVATE CH572_MOD_INDEX=${CH572_MOD_INDEX})
	endif()
	target_include_directories(${target} SYSTEM PRIVATE ${CH572_SDK_DIR}/EXAM/RF/LIB)
	target_link_libraries(${target} PRIVATE ${CH572_SDK_DIR}/EXAM/RF/LIB/libCH57xRF.a)
endfunction()
