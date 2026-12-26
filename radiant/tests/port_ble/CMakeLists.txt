# SPDX-License-Identifier: Apache-2.0
#
# The small BLE peripheral of port/ble, without a radio: the connection's
# schedule and acknowledgements, the attribute server, and the Fitness Machine
# Service over the real FTMS core and control arbiter. The tests play the
# phone, honest and not.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_port_ble_tests)

target_sources(app PRIVATE
  src/test_att.c
  src/test_conn.c
  src/test_ftms.c
  ../../port/ble/ble_att.c
  ../../port/ble/ble_conn.c
  ../../port/ble/ble_ftms.c
  ../../src/ble/radiant_ble_ftms_core.c
  ../../src/ble/radiant_ctrl_arbiter.c
)
# SECURITY=1: with pairing and encryption, against a central played by the test.
if(SECURITY)
  target_sources(app PRIVATE
    src/fake_chip.c
    src/test_crypto.c
    src/test_secure.c
    ../../port/ble/ble_crypto.c
    ../../port/ble/ble_rand.c
    ../../port/ble/ble_smp.c
  )
  target_compile_definitions(app PRIVATE BLE_SECURITY=1 BLE_CRYPTO_TEST=1)
  # BUTTON=1 as well: a pairing needs the button, which every test then holds.
  if(BUTTON)
    target_sources(app PRIVATE src/test_pair.c ../../port/ble/ble_pair.c
      ../../../apps/common/eq_hold.c)
    target_include_directories(app PRIVATE ../../../apps/common)
    target_compile_definitions(app PRIVATE BLE_PAIR_BUTTON=1)
  endif()
endif()
# src holds the fake chip's ble_chip.h.
target_include_directories(app PRIVATE src ../../port/ble ../../include)
