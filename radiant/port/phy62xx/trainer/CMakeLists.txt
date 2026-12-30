# SPDX-License-Identifier: Apache-2.0
#
# The smart trainer (port/trainer/) on a PHY62xx module (the Ai-Thinker PB-03F),
# over ANT+ (FE-C). Its Bluetooth twin is ../trainer_ble/: this chip runs one
# radio or the other. Build (port/phy62xx/README.md):
#
#   cmake -G Ninja -B build -DPHY62XX_SDK_DIR=<SDK> \
#         -DCMAKE_TOOLCHAIN_FILE=../arm-gcc.cmake radiant/port/phy62xx/trainer
#   cmake --build build
#
# A product passes names from trainer_main.c in TRAINER_DEFINES.

cmake_minimum_required(VERSION 3.20)
project(phy62xx_trainer C)

set(TRAINER_DEFINES "" CACHE STRING "Overrides, e.g. TRAINER_DEVICE_NUMBER=23199")

get_filename_component(RADIANT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include(${RADIANT_ROOT}/port/baremetal/radiant_baremetal.cmake)
include(${RADIANT_ROOT}/port/phy62xx/phy62xx.cmake)
include(${RADIANT_ROOT}/port/phy62xx/trainer/trainer_app.cmake)

add_executable(phy62xx_trainer ../phy62xx_app_radiant.c)
phy62xx_trainer_app(phy62xx_trainer)
# The model's tick waits for this much radio silence. The M0 has no divider, so
# more than the CH572's 1 ms. On the bench a tick took at most 181 us (2026-12-30;
# console s, "model").
target_compile_definitions(phy62xx_trainer PRIVATE TRAINER_MODEL_US=5000u)
radiant_baremetal_add(phy62xx_trainer NO_NOISE_LOG PROFILES fec
	CONFIG_HEADER ${CMAKE_CURRENT_LIST_DIR}/radiant_config.h)
phy62xx_image(phy62xx_trainer)
phy62xx_stage2()
