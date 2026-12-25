# SPDX-License-Identifier: Apache-2.0
#
# The nRF backend's completion path. radiant_radio_nrf.c decides when a grant
# is given back, and that decision is in its interrupt handler, which no other
# application compiles. This one includes the file against register models, so
# the only production code under test is the backend itself.

cmake_minimum_required(VERSION 3.20.0)

list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/../..")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_backend_tests)

# -DBACKEND_LP=1 (scenario radiant.backend.lp): the same backend with
# CONFIG_RADIANT_NRF_LOW_POWER and its simulated GRTC/HFXO instead of the MPSL
# gate. The two configurations define the same symbols, so one image each.
# -DBACKEND_LP_RTC=1 as well (scenario radiant.backend.lp_rtc): the same
# low-power cases against a simulated RTC1 and nRF52 TIMER (LPT_RTC), plus
# RTC1's own cases in src_lp_rtc/.
# -DBACKEND_LP_MPSL=1 (scenario radiant.backend.lp_mpsl): the option on the
# MPSL gate's build (pass B6), the gate stubbed, in src_lp_mpsl/.
if(BACKEND_LP_MPSL)
  file(GLOB suite_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src_lp_mpsl/*.c")
  set(under_test "${CMAKE_CURRENT_SOURCE_DIR}/backend_lp_mpsl_under_test.c")
elseif(BACKEND_LP)
  file(GLOB suite_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src_lp/*.c")
  if(BACKEND_LP_RTC)
    file(GLOB rtc_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src_lp_rtc/*.c")
    list(APPEND suite_sources ${rtc_sources})
    target_compile_definitions(app PRIVATE LPT_RTC=1)
  endif()
  set(under_test "${CMAKE_CURRENT_SOURCE_DIR}/backend_lp_under_test.c")
  # Stream E2's options (-DBACKEND_LP_H1=1 CONSTLAT at XOTUNED, -DBACKEND_LP_H2=1
  # the CONSTLAT gap, -DBACKEND_LP_CB=1 the short release): every low-power
  # case with them on, plus src_lp_e2/ (whose cases test each option that is on).
  set(lp_e2 OFF)
  if(BACKEND_LP_H1)
    target_compile_definitions(app PRIVATE LPT_H1=1)
    set(lp_e2 ON)
  endif()
  if(BACKEND_LP_H2)
    target_compile_definitions(app PRIVATE LPT_H2=1)
    set(lp_e2 ON)
  endif()
  if(BACKEND_LP_CB)
    target_compile_definitions(app PRIVATE LPT_CB=1)
    set(lp_e2 ON)
  endif()
  if(lp_e2)
    file(GLOB e2_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src_lp_e2/*.c")
    list(APPEND suite_sources ${e2_sources})
  endif()
else()
  file(GLOB suite_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c")
  set(under_test "${CMAKE_CURRENT_SOURCE_DIR}/backend_under_test.c")
  # -DBACKEND_SHORT_MATCH=1 (scenario radiant.backend.short_match): the same
  # suite with CONFIG_RADIANT_SEARCH_SHORT_MATCH, the shipping default (ADR
  # 0022), so test_caps_parity.c compares the shipping row (wildcard on). On
  # nRF the option changes only caps.filter_wildcard_dev, so every src/ case
  # runs unchanged.
  if(BACKEND_SHORT_MATCH)
    target_compile_definitions(app PRIVATE BACKEND_SHORT_MATCH=1)
  endif()
  # -DBACKEND_NRF_1MBIT=1 (scenario radiant.backend.nrf_1mbit): the same suite
  # without CONFIG_RADIANT_NRF_TX_BLE_1MBIT, which every other build has (ADR 0032).
  if(BACKEND_NRF_1MBIT)
    target_compile_definitions(app PRIVATE BACKEND_NRF_1MBIT=1)
  endif()
  # -DBACKEND_LR_CODED=1 (scenario radiant.backend.lr_coded): the same suite with
  # the coded PHY, plus src_lr_coded/. test_caps_parity.c is left out: its rows
  # have no coded PHY.
  if(BACKEND_LR_CODED)
    target_compile_definitions(app PRIVATE BACKEND_LR_CODED=1)
    file(GLOB lr_coded_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src_lr_coded/*.c")
    list(FILTER suite_sources EXCLUDE REGEX "/test_caps_parity\\.c$")
    list(APPEND suite_sources ${lr_coded_sources})
  endif()
  # -DBACKEND_CC4=1 (scenario radiant.backend.cc4): the same suite on a TIMER
  # with four compare channels, plus src_cc4/.
  if(BACKEND_CC4)
    target_compile_definitions(app PRIVATE BACKEND_CC4=1)
    file(GLOB cc4_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src_cc4/*.c")
    list(APPEND suite_sources ${cc4_sources})
  endif()
endif()
target_sources(app PRIVATE ${suite_sources})
target_sources(app PRIVATE
  "${under_test}"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../src/radiant_addr_split.c")

target_include_directories(app BEFORE PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/fakes")
target_include_directories(app PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../src")
