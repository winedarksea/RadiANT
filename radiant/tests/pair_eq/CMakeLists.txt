# SPDX-License-Identifier: Apache-2.0
# Lockstep simulation of the rear and the front gear changer, and a lever
# (README in src/harness.c). A bench tool, not in the suite: no testcase.yaml.
# The lever's build: west build --no-sysbuild ... -- -DPAIR_LEVER=1 -DCONF_FILE=lever.conf.
cmake_minimum_required(VERSION 3.20.0)
list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/../..")
if(PAIR_LEVER)
  set(KCONFIG_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../apps/remote/Kconfig")
endif()
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_pair_eq)
set(eq ../../../apps/equipment/src)
set(rm ../../../apps/remote/src)
target_sources(app PRIVATE src/harness.c ../fake_radio.c)
if(PAIR_LEVER)
  target_sources(app PRIVATE src/lever.c ${rm}/main.c ${rm}/rm_link.c
    ${rm}/rm_multi.c ${rm}/rm_buttons.c ${rm}/rm_btn.c ../../../apps/common/eq_hold.c)
  set(app_main ${rm}/main.c)
else()
  target_sources(app PRIVATE src/node.c
    ${eq}/main.c ${eq}/eq_glue.c ${eq}/eq_fwd.c ${eq}/eq_store.c ${eq}/eq_reset.c
    ${eq}/eq_evq.c)
  target_sources_ifdef(CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR app PRIVATE ${eq}/eq_gpair.c)
  target_link_options(app PUBLIC -Wl,--wrap=eq_store_reset_mark)
  set(app_main ${eq}/main.c)
endif()
set_source_files_properties(${app_main} PROPERTIES COMPILE_DEFINITIONS "main=app_main")
target_include_directories(app PRIVATE ".." "../../src/ant_api" "../../../apps/common" ${eq} ${rm})
# Entries of the logs, 320 bytes each or so: 2000000 for runs of many minutes.
set(PAIR_LOG 200000 CACHE STRING "entries of the fake radio logs")
target_compile_definitions(app PRIVATE FAKE_RADIO_ARM_LOG_MAX=${PAIR_LOG} FAKE_RADIO_EVENT_LOG_MAX=${PAIR_LOG})
