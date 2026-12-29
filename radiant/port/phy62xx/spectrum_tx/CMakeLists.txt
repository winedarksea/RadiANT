# SPDX-License-Identifier: Apache-2.0
#
# spectrum_tx on a PHY62xx module: back-to-back ANT frames for a spectrum
# analyser, as radiant/samples/spectrum_tx sends them on the nRF boards. Not
# a product image: it is loaded into RAM through the light's console loader
# (loader/README.md) for a measurement, and a reset brings the flash image
# back. Build as the light (port/phy62xx/README.md):
#
#   cmake -G Ninja -B build/pb03f_spectrum_tx -DPHY62XX_SDK_DIR=<SDK> \
#         -DCMAKE_TOOLCHAIN_FILE=radiant/port/phy62xx/arm-gcc.cmake \
#         radiant/port/phy62xx/spectrum_tx
#   cmake --build build/pb03f_spectrum_tx

cmake_minimum_required(VERSION 3.20)
project(radiant_spectrum_tx_phy62xx C)

get_filename_component(RADIANT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include(${RADIANT_ROOT}/port/baremetal/radiant_baremetal.cmake)
include(${RADIANT_ROOT}/port/phy62xx/phy62xx.cmake)

add_executable(spectrum_tx main.c)
target_compile_options(spectrum_tx PRIVATE -Wall)
radiant_baremetal_add(spectrum_tx
	CONFIG_HEADER ${CMAKE_CURRENT_LIST_DIR}/radiant_config.h)
phy62xx_image(spectrum_tx)
phy62xx_stage2()
