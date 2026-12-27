# SPDX-License-Identifier: Apache-2.0
#
# apps/equipment/tests/slots - when the component's own beacon goes out: the
# application's main.c, eq_glue.c and the stub kind on radiant itself, with
# tests/fake_radio.c for a radio that logs every transmit. Reached by the
# ztest job's `-T app/apps/equipment/tests`.

cmake_minimum_required(VERSION 3.20.0)

list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/../../../../radiant")
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(equipment_slots_tests)

set(eq ../../src)
set(radiant ../../../../radiant)
target_sources(app PRIVATE ${radiant}/tests/fake_radio.c
  ${eq}/main.c ${eq}/eq_glue.c ${eq}/eq_evq.c)
target_sources_ifdef(CONFIG_EQUIPMENT_KIND_STUB app PRIVATE src/main.c ${eq}/kind_stub.c)
if(CONFIG_SLOTS_STUB_BURST)
  target_link_options(app PUBLIC -Wl,--wrap=radiant_ant_burst_tx
    -Wl,--wrap=radiant_ant_broadcast_message_tx)
endif()
if(CONFIG_EQUIPMENT_KIND_SHIFTING)
  target_sources(app PRIVATE src/rear.c ${eq}/kind_shifting.c ${eq}/eq_fwd.c
    ${eq}/eq_gpair.c ${eq}/eq_store.c ${eq}/eq_reset.c)
  # what only the shell uses
  set_source_files_properties(${eq}/kind_shifting.c PROPERTIES COMPILE_OPTIONS -Wno-unused-function)
  target_link_options(app PUBLIC -Wl,--wrap=eq_kind_page_take)
endif()
# its main() is the test's to call
set_source_files_properties(${eq}/main.c PROPERTIES COMPILE_DEFINITIONS "main=equipment_main")
target_compile_definitions(app PRIVATE FAKE_RADIO_ARM_LOG_MAX=8192 FAKE_RADIO_EVENT_LOG_MAX=8192)
target_include_directories(app PRIVATE ${radiant}/tests ${radiant}/src/ant_api
  ../../../common ${eq})
