# SPDX-License-Identifier: Apache-2.0
#
# An app that replaces the CH572's resident loader (port/ch572/README.md, "No
# button"): cmake -DCH572_LOADER_BIN=<.../ch572_loader.bin> ...

cmake_minimum_required(VERSION 3.20)
project(ch572_loader_update C ASM)

include(${CMAKE_CURRENT_LIST_DIR}/../ch572.cmake)

set(CH572_LOADER_BIN "" CACHE FILEPATH "The new resident loader, ch572_loader.bin")
if(NOT EXISTS "${CH572_LOADER_BIN}")
	message(FATAL_ERROR "Set CH572_LOADER_BIN to the new loader's .bin")
endif()

add_executable(ch572_loader_update main.c image.S ${CMAKE_CURRENT_LIST_DIR}/../ch572_flash.c)
target_compile_options(ch572_loader_update PRIVATE -Wall -Wextra)
set_source_files_properties(image.S PROPERTIES
	COMPILE_DEFINITIONS "LOADER_BIN=\"${CH572_LOADER_BIN}\""
	OBJECT_DEPENDS "${CH572_LOADER_BIN}")
ch572_image(ch572_loader_update)
