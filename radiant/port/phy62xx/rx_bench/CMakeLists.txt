# SPDX-License-Identifier: Apache-2.0
#
# rx_bench on a PHY62xx module: the reception bench image (README.md here).
# Not a product image: it is loaded into RAM through the light's console
# loader (loader/README.md), and a reset brings the flash image back.
#
#   cmake -G Ninja -B build/pb_rxb -DPHY62XX_SDK_DIR=<SDK> \
#         -DCMAKE_TOOLCHAIN_FILE=radiant/port/phy62xx/arm-gcc.cmake \
#         radiant/port/phy62xx/rx_bench
#   cmake --build build/pb_rxb

cmake_minimum_required(VERSION 3.20)
project(radiant_rx_bench_phy62xx C)

get_filename_component(RADIANT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include(${RADIANT_ROOT}/port/baremetal/radiant_baremetal.cmake)
include(${RADIANT_ROOT}/port/phy62xx/phy62xx.cmake)

add_executable(rx_bench main.c)
target_compile_options(rx_bench PRIVATE -Wall)
# The backend's four bench hooks (radiant_phy62xx.h). No other image sets it.
target_compile_definitions(rx_bench PRIVATE RADIANT_PHY62XX_BENCH=1)
radiant_baremetal_add(rx_bench
	CONFIG_HEADER ${CMAKE_CURRENT_LIST_DIR}/radiant_config.h)
phy62xx_image(rx_bench)
phy62xx_stage2()
