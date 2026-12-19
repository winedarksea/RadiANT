# SPDX-License-Identifier: Apache-2.0
#
# radiant/tests/ble_ecomp - the Equipment Component Service's BLE binding
# (radiant_ble_ecomp_core.c, kernel-free) on the component core
# (radiant_act_core.c) with ../act's test kind, all compiled unmodified as
# radiant/CMakeLists.txt compiles them.
#
# - test_ecomp_gatt.c: every common-characteristic GATT vector of
#   tests/vectors/ecomp/*.json (generated header,
#   tools/gen_ecomp_gatt_vectors.py), UUIDs, Feature, advertising, Status.
# - test_ecomp_flow.c: the Control Point flow, the security gate, RACP,
#   bond to slot, revocation, contention.
# - test_ecomp_parity.c: the reference model's BLE transcripts
#   (tools/ec_core_parity.py --ble) replayed byte for byte.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_ble_ecomp_tests)

target_sources(app PRIVATE
  src/fixture.c
  src/test_ecomp_gatt.c
  src/test_ecomp_flow.c
  src/test_ecomp_parity.c
  ../act/src/test_kind.c
  ../../src/ble/radiant_ble_ecomp_core.c
  ../../src/profiles/radiant_profile_actuator.c
  ../../src/profiles/radiant_act_auth.c
  ../../src/profiles/radiant_act_core.c
  ../../src/radiant_sec_aes.c
  ../../src/ext/radiant_x25519.c
)
target_include_directories(app PRIVATE ../../include src ../act/src)
target_compile_definitions(app PRIVATE
  CONFIG_RADIANT_SEC=1
  CONFIG_RADIANT_SEC_PAIRING_X25519=1
  CONFIG_RADIANT_SEC_X25519=1
  CONFIG_RADIANT_ACT_SLOTS=8
  CONFIG_RADIANT_BLE_ECOMP=1
  # the reference model's queues are unbounded (as in ../act)
  RADIANT_ACT_TAGGED_Q=1024u
  RADIANT_ACT_PUBLIC_Q=1024u
  RADIANT_ACT_REPEAT_Q=512u
  # the parity transcripts hold more links than a product's BT_MAX_CONN,
  # and drain once per step
  RADIANT_BLE_ECOMP_LINKS=16u
  RADIANT_BLE_ECOMP_QUEUE=128u
)
