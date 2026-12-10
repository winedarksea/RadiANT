# SPDX-License-Identifier: Apache-2.0
#
# Device provenance's nRF52840 shell self-test (provenance package 5): the
# PSA seam on Oberon (CC310 random), with the published primitive vectors and
# the core end to end, run from a shell command on a board with no debugger
# attached - the Pro Micro (promicro_nrf52840/nrf52840/uf2). radiant/tests
# itself does not fit an nRF52840 (175 KB over at verbose asserts), which is
# why this is a separate, small image.
#
# NOT a twister application: there is no testcase.yaml here, so CI's
# `twister -T app/radiant/tests` walks past it. Build it by hand:
#
#   west build -b promicro_nrf52840/nrf52840/uf2 radiant/tests/prov_selftest
#
# The Pro Micro has no button, so the image carries the phase 0 spike's safety
# net (src/safe_nrf52.c): `bootloader` on the shell, a 1200-baud touch, the
# watchdog and a fatal error all end in the UF2 bootloader.
cmake_minimum_required(VERSION 3.20.0)

list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/../..")

# ADR 0030 phase 3 (pq.conf, test images only). NCS v3.4.0's
# nrf_security/cmake/psa_crypto_want_config.cmake never copies these Kconfig
# symbols into the generated PSA_WANT header, although its template lists them
# and the PSA_NEED side is generated: without this the build stops at
# oberon-psa-crypto/core/check_crypto_config.h ("PSA_WANT_ALG_ML_DSA defined,
# but not all prerequisites"). The variables must exist before
# find_package(Zephyr), which is where nrf_security writes the header.
if("${EXTRA_CONF_FILE}" MATCHES "pq\\.conf")
  foreach(want
      PSA_WANT_ALG_ML_DSA PSA_WANT_ALG_ML_KEM PSA_WANT_ALG_SHAKE128_256
      PSA_WANT_ML_DSA_KEY_SIZE_44 PSA_WANT_ML_KEM_KEY_SIZE_768
      PSA_WANT_KEY_TYPE_ML_DSA_KEY_PAIR_BASIC PSA_WANT_KEY_TYPE_ML_DSA_KEY_PAIR_IMPORT
      PSA_WANT_KEY_TYPE_ML_DSA_KEY_PAIR_EXPORT PSA_WANT_KEY_TYPE_ML_DSA_KEY_PAIR_GENERATE
      PSA_WANT_KEY_TYPE_ML_DSA_PUBLIC_KEY
      PSA_WANT_KEY_TYPE_ML_KEM_KEY_PAIR_BASIC PSA_WANT_KEY_TYPE_ML_KEM_KEY_PAIR_IMPORT
      PSA_WANT_KEY_TYPE_ML_KEM_KEY_PAIR_EXPORT PSA_WANT_KEY_TYPE_ML_KEM_KEY_PAIR_GENERATE
      PSA_WANT_KEY_TYPE_ML_KEM_PUBLIC_KEY)
    set(${want} 1)
  endforeach()
endif()

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_prov_selftest)

target_sources(app PRIVATE
  src/main.c
  src/safe_nrf52.c
  # ADR 0030 phase 3: `pvpq pq` (pq.conf) and `pvpq bench`.
  src/pq.c
  # The RAM storage seam and the radio HAL stand-in the unit tests use: the
  # self-test touches no flash and no radio.
  "${CMAKE_CURRENT_SOURCE_DIR}/../fake_nvm.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../fake_radio.c"
  # Frozen vector set 1 (generated prov_set1_vectors.h), as radiant/tests.
  "${CMAKE_CURRENT_SOURCE_DIR}/../prov_set1_runner.c"
)
target_include_directories(app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")

# ADR 0030 phase 3 (pq.conf): ML-KEM's driver wrapper in NCS v3.4.0 calls two
# Oberon functions under names the Oberon drop does not declare; see
# src/ncs_kem_fix.h. Applied to that one NCS source file, in this image only.
if("${EXTRA_CONF_FILE}" MATCHES "pq\\.conf" AND TARGET psa_core)
  set_source_files_properties(
    ${ZEPHYR_NRF_MODULE_DIR}/subsys/nrf_security/src/psa_crypto_driver_wrappers.c
    TARGET_DIRECTORY psa_core
    PROPERTIES COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/src/ncs_kem_fix.h")
endif()
