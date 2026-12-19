# SPDX-License-Identifier: Apache-2.0
#
# radiant/tests/bsim/peripheral - the peripheral image of the BabbleSim GATT
# loop tests: the module's SIG services, advertising and pairing window on
# nrf52_bsim, driven by the radiant_sensor_* publishers. Run against
# ../central by the scripts in ../test_scripts (docs/testing.md, "BabbleSim
# GATT loop tests").

cmake_minimum_required(VERSION 3.20.0)

list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/../../..")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_bsim_peripheral)

add_subdirectory(${ZEPHYR_BASE}/tests/bsim/babblekit babblekit)
target_link_libraries(app PRIVATE babblekit)

target_sources(app PRIVATE src/main.c src/periph.c)
if(CONFIG_RADIANT_BLE_ECOMP)
  # radiant.bsim.peripheral_ecomp: the Equipment Component Service with
  # the test kind of radiant/tests/act on radiant_act_core.
  target_sources(app PRIVATE src/ecomp.c ../../act/src/test_kind.c)
  target_include_directories(app PRIVATE ../../act/src)
endif()
target_include_directories(app PRIVATE ../common)

zephyr_include_directories(
  ${BSIM_COMPONENTS_PATH}/libUtilv1/src/
  ${BSIM_COMPONENTS_PATH}/libPhyComv1/src/
  )
