# SPDX-License-Identifier: Apache-2.0
# Two-node lockstep simulation of the rear and the front gear changer
# (README in src/harness.c). A bench tool, not in the suite: no testcase.yaml.
cmake_minimum_required(VERSION 3.20.0)
list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/../..")
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_pair_eq)
set(eq ../../../apps/equipment/src)
target_sources(app PRIVATE src/harness.c src/node.c ../fake_radio.c
  ${eq}/main.c ${eq}/eq_glue.c ${eq}/eq_fwd.c ${eq}/eq_store.c)
target_sources_ifdef(CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR app PRIVATE ${eq}/eq_gpair.c)
set_source_files_properties(${eq}/main.c PROPERTIES COMPILE_DEFINITIONS "main=eq_main")
target_include_directories(app PRIVATE ".." "../../src/ant_api" ${eq})
target_compile_definitions(app PRIVATE FAKE_RADIO_ARM_LOG_MAX=2000000 FAKE_RADIO_EVENT_LOG_MAX=2000000)
