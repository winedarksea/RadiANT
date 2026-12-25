# SPDX-License-Identifier: Apache-2.0
#
# A mainline GCC for RISC-V, bare metal; WCH's own is not needed.
# RISCV_GCC_PREFIX names it, e.g. riscv-none-elf- or a Zephyr SDK's
# .../riscv64-zephyr-elf/bin/riscv64-zephyr-elf- ; riscv-none-elf- on PATH if
# unset.

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR riscv32)

if(NOT RISCV_GCC_PREFIX)
	set(RISCV_GCC_PREFIX "$ENV{RISCV_GCC_PREFIX}")
endif()
if(NOT RISCV_GCC_PREFIX)
	set(RISCV_GCC_PREFIX "riscv-none-elf-")
endif()
set(RISCV_GCC_PREFIX "${RISCV_GCC_PREFIX}" CACHE STRING "RISC-V GCC prefix")

if(CMAKE_HOST_WIN32)
	set(_exe ".exe")
endif()
set(CMAKE_C_COMPILER "${RISCV_GCC_PREFIX}gcc${_exe}")
set(CMAKE_ASM_COMPILER "${RISCV_GCC_PREFIX}gcc${_exe}")
set(CMAKE_OBJCOPY "${RISCV_GCC_PREFIX}objcopy${_exe}" CACHE FILEPATH "")
set(CMAKE_SIZE "${RISCV_GCC_PREFIX}size${_exe}" CACHE FILEPATH "")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
