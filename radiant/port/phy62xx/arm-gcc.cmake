# SPDX-License-Identifier: Apache-2.0
#
# A GCC for Cortex-M, bare metal. ARM_GCC_PREFIX names it, e.g.
# arm-none-eabi- (Arm's toolchain) or a Zephyr SDK's
# .../arm-zephyr-eabi/bin/arm-zephyr-eabi- ; arm-none-eabi- on PATH if unset.

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR arm)

if(NOT ARM_GCC_PREFIX)
	set(ARM_GCC_PREFIX "$ENV{ARM_GCC_PREFIX}")
endif()
if(NOT ARM_GCC_PREFIX)
	set(ARM_GCC_PREFIX "arm-none-eabi-")
endif()
set(ARM_GCC_PREFIX "${ARM_GCC_PREFIX}" CACHE STRING "Cortex-M GCC prefix")

if(CMAKE_HOST_WIN32)
	set(_exe ".exe")
endif()
set(CMAKE_C_COMPILER "${ARM_GCC_PREFIX}gcc${_exe}")
set(CMAKE_ASM_COMPILER "${ARM_GCC_PREFIX}gcc${_exe}")
set(CMAKE_OBJCOPY "${ARM_GCC_PREFIX}objcopy${_exe}" CACHE FILEPATH "")
set(CMAKE_SIZE "${ARM_GCC_PREFIX}size${_exe}" CACHE FILEPATH "")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
