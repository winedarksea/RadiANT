# SPDX-License-Identifier: Apache-2.0
#
# RadiANT without an operating system: the core, the ANT-style API and the
# profiles a product picks, for any bare-metal build (port/README.md).
#
#   include(<radiant>/port/baremetal/radiant_baremetal.cmake)
#   radiant_baremetal_add(my_image PROFILES light)
#
# adds the sources and include paths to `my_image`. NO_NOISE_LOG leaves out the
# noise-floor record (radiant_noise_none.c), for an image that logs nothing. The port supplies the
# rest: a radio backend (radiant_radio_hal.h), radiant_port_uptime_ms() and,
# for a real console or fault handler, the other hooks in radiant_port.h.
# Configuration is a header forced in with -include, which sets what the
# image changes and then includes <radiant/radiant_baremetal_config.h> for
# the defaults (see port/phy62xx/light/radiant_config.h).

get_filename_component(RADIANT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)

set(RADIANT_BAREMETAL_CORE_SOURCES
	${RADIANT_ROOT}/src/radiant_ack.c
	${RADIANT_ROOT}/src/radiant_burst.c
	${RADIANT_ROOT}/src/radiant_channel.c
	${RADIANT_ROOT}/src/radiant_crc_repair.c
	${RADIANT_ROOT}/src/radiant_event.c
	${RADIANT_ROOT}/src/radiant_frame.c
	${RADIANT_ROOT}/src/radiant_noise.c
	${RADIANT_ROOT}/src/radiant_profile_sanity.c
	${RADIANT_ROOT}/src/radiant_sched.c
	${RADIANT_ROOT}/src/radiant_search.c
	${RADIANT_ROOT}/src/ant_api/radiant_ant.c
	${RADIANT_ROOT}/port/baremetal/radiant_port.c
)

# Profiles: what each needs on top of the core.
set(RADIANT_BAREMETAL_PROFILE_common
	${RADIANT_ROOT}/src/profiles/radiant_profile_bits.c
	${RADIANT_ROOT}/src/profiles/radiant_profile_common.c
)
set(RADIANT_BAREMETAL_PROFILE_light
	${RADIANT_ROOT}/src/profiles/radiant_profile_light.c
	${RADIANT_ROOT}/src/profiles/radiant_light_master.c
	${RADIANT_ROOT}/src/profiles/radiant_light_sync.c
	${RADIANT_ROOT}/src/profiles/radiant_light_beacon.c
)
set(RADIANT_BAREMETAL_PROFILE_hr
	${RADIANT_ROOT}/src/profiles/radiant_profile_compat.c
	${RADIANT_ROOT}/src/profiles/radiant_profile_handoff.c
	${RADIANT_ROOT}/src/profiles/radiant_profile_hr.c
	${RADIANT_ROOT}/src/profiles/radiant_profile_sched.c
	${RADIANT_ROOT}/src/profiles/radiant_profile_schedule.c
	${RADIANT_ROOT}/src/profiles/radiant_profile_telemetry.c
)

set(RADIANT_BAREMETAL_PROFILE_fec
	${RADIANT_ROOT}/src/profiles/radiant_profile_fec_inbox.c
	${RADIANT_ROOT}/src/profiles/radiant_profile_fec_tx.c
	${RADIANT_ROOT}/src/profiles/radiant_profile_handoff.c
	${RADIANT_ROOT}/src/profiles/radiant_profile_sched.c
	${RADIANT_ROOT}/src/profiles/radiant_profile_schedule.c
	${RADIANT_ROOT}/src/profiles/radiant_profile_telemetry.c
)

function(radiant_baremetal_add target)
	cmake_parse_arguments(RB "NO_NOISE_LOG" "CONFIG_HEADER" "PROFILES" ${ARGN})
	set(srcs ${RADIANT_BAREMETAL_CORE_SOURCES})
	if(RB_NO_NOISE_LOG)
		list(REMOVE_ITEM srcs ${RADIANT_ROOT}/src/radiant_noise.c)
		list(APPEND srcs ${RADIANT_ROOT}/port/baremetal/radiant_noise_none.c)
	endif()
	if(RB_PROFILES)
		list(APPEND srcs ${RADIANT_BAREMETAL_PROFILE_common})
	endif()
	foreach(p ${RB_PROFILES})
		if(NOT DEFINED RADIANT_BAREMETAL_PROFILE_${p})
			message(FATAL_ERROR "radiant_baremetal_add: no profile '${p}'")
		endif()
		list(APPEND srcs ${RADIANT_BAREMETAL_PROFILE_${p}})
	endforeach()
	list(REMOVE_DUPLICATES srcs)
	target_sources(${target} PRIVATE ${srcs})
	# The shims first: they stand in for the Zephyr headers the core names.
	target_include_directories(${target} BEFORE PRIVATE
		${RADIANT_ROOT}/port/baremetal/include
		${RADIANT_ROOT}/include
		${RADIANT_ROOT}/src)
	if(RB_CONFIG_HEADER)
		target_compile_options(${target} PRIVATE "SHELL:-include ${RB_CONFIG_HEADER}")
	else()
		target_compile_options(${target} PRIVATE
			"SHELL:-include ${RADIANT_ROOT}/port/baremetal/include/radiant/radiant_baremetal_config.h")
	endif()
endfunction()
