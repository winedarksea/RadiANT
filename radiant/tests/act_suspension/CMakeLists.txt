# SPDX-License-Identifier: Apache-2.0
#
# radiant/tests/act_suspension - the suspension kind
# (src/profiles/radiant_act_suspension.c, docs/radiant-actuator.md section
# 25) on the component core and its BLE binding, on native_sim, compiled
# unmodified as radiant/CMakeLists.txt compiles them.
#
# - test_susp_kind.c: the section 25 cases and the suspension scenarios of
#   tests/vectors/ecomp/traces/actuator.json, written out.
# - test_susp_vectors.c: every vector of tests/vectors/ecomp/suspension.json
#   and the suspension byte strings of the traces (generated header,
#   tools/gen_ecomp_kind_vectors.py suspension).
# - test_susp_parity.c: the reference model's suspension transcripts
#   (tools/ec_kind_parity.py suspension) replayed byte for byte, RadiANT
#   and BLE.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_act_suspension_tests)

target_sources(app PRIVATE
  src/test_susp_kind.c
  src/test_susp_vectors.c
  src/test_susp_parity.c
  ../../src/profiles/radiant_act_suspension.c
  ../../src/ble/radiant_ble_ecomp_core.c
  ../../src/profiles/radiant_profile_actuator.c
  ../../src/profiles/radiant_act_auth.c
  ../../src/profiles/radiant_act_core.c
  ../../src/radiant_sec_aes.c
  ../../src/ext/radiant_x25519.c
)
target_include_directories(app PRIVATE ../../include src)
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
  # the parity transcripts hold more links than a product's BT_MAX_CONN
  RADIANT_BLE_ECOMP_LINKS=16u
  RADIANT_BLE_ECOMP_QUEUE=128u
)
