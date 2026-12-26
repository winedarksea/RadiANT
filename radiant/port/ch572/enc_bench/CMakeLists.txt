# SPDX-License-Identifier: Apache-2.0
#
# What Bluetooth's cryptography costs on a CH572 (docs/ch572-ble-encryption.md):
# time, stack and known answers, no radio. Build: port/ch572/README.md.
#   -DENC_SRAM=ON        AES and P-256's multiplication run from SRAM
#   -DP256M_DIR=<...>    also measure p256-m, from a copy outside this repository

cmake_minimum_required(VERSION 3.20)
project(ch572_enc_bench C ASM)

include(${CMAKE_CURRENT_LIST_DIR}/../ch572.cmake)

option(ENC_SRAM "AES and P-256's multiplication from SRAM" OFF)
option(ENC_TABLE_SRAM "AES's table in SRAM too" OFF)
set(P256M_DIR "" CACHE PATH "p256-m.c and p256-m.h, with stubs for the headers it includes")

add_executable(ch572_enc_bench main.c ../../ble/ble_crypto.c ../ch572_mem.c ../ch572_noise.c
	../../../src/radiant_sec_aes.c)
target_include_directories(ch572_enc_bench PRIVATE ../../ble ../../../include)
target_compile_options(ch572_enc_bench PRIVATE -Wall -Wextra)
if(ENC_SRAM)
	target_compile_definitions(ch572_enc_bench PRIVATE
		"BLE_AES_FAST=__attribute__((section(\".highcode.aes\")))"
		"BLE_P256_FAST=__attribute__((section(\".highcode.p256\")))")
endif()
if(ENC_TABLE_SRAM)
	target_compile_definitions(ch572_enc_bench PRIVATE
		"BLE_AES_TABLE=__attribute__((section(\".data.aes\")))")
endif()
if(P256M_DIR)
	target_sources(ch572_enc_bench PRIVATE ${P256M_DIR}/p256-m.c)
	target_include_directories(ch572_enc_bench PRIVATE ${P256M_DIR})
	target_compile_definitions(ch572_enc_bench PRIVATE ENC_P256M MBEDTLS_PSA_P256M_DRIVER_ENABLED)
endif()
ch572_image(ch572_enc_bench)
