# SPDX-License-Identifier: Apache-2.0
#
# radiant/tests/fan - the fan kind (radiant/src/profiles/radiant_act_fan.c,
# docs/radiant-future-components.md section 12) on the component core and
# its BLE binding, all compiled unmodified as radiant/CMakeLists.txt
# compiles them.
#
# - test_fan_vectors.c: every vector of tests/vectors/ecomp/fan.json
#   (generated header, tools/gen_ecomp_fan_vectors.py), both ways.
# - test_fan_kind.c: section 12 case by case, and the scenarios of
#   tests/vectors/ecomp/traces/fan.json step for step.
# - test_fan_parity.c: the reference model's fan transcripts
#   (tools/ec_kind_parity.py) replayed byte for byte, RadiANT and BLE.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_fan_tests)

target_sources(app PRIVATE
  src/test_fan_vectors.c
  src/test_fan_kind.c
  src/test_fan_parity.c
  ../../src/profiles/radiant_act_fan.c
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
