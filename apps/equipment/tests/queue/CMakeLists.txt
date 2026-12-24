# SPDX-License-Identifier: Apache-2.0
#
# apps/equipment/tests/queue - a kind's own channel while the system work queue is
# busy (a write to flash, a reset): the kind's file as the app compiles it, with
# radiant's channel calls counted by the test. One scenario a kind. Reached by the
# ztest job's `-T app/apps/equipment/tests`.

cmake_minimum_required(VERSION 3.20.0)

list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/../../../../radiant")
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(equipment_queue_tests)

set(eq ../../src)
set(radiant ../../../../radiant)
target_sources(app PRIVATE src/main.c src/log.c ${radiant}/tests/fake_radio.c ${eq}/eq_glue.c ${eq}/eq_evq.c)
# the button and the light, over the same kind (src/button.c)
target_sources(app PRIVATE src/button.c ${eq}/eq_button.c ../../../common/eq_hold.c)
target_sources_ifdef(CONFIG_EQUIPMENT_SHIFTING_LINK app PRIVATE ${eq}/eq_fwd.c)
target_sources_ifdef(CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR app PRIVATE ${eq}/eq_gpair.c)
target_include_directories(app PRIVATE ${radiant}/tests ${radiant}/src/ant_api
  ../../../common ${eq})
