# SPDX-License-Identifier: Apache-2.0
#
# radiant/tests/act_tire - the tire (future-components section 5, kind 5,
# device type 0x65) on the component core, kernel-free on native_sim:
# radiant_act_tire.c on radiant_act_core.c, and on radiant_ble_ecomp_core.c
# for the BLE binding, all compiled unmodified as radiant/CMakeLists.txt
# compiles them.
#
# - test_tire_vectors.c: every vector of tests/vectors/ecomp/tire.json
#   (pages 1-4, the Control Point), the reference devices' declarations
#   and features, Tire Data (generated header, tools/gen_ecomp_kind_vectors.py tire).
# - test_tire_cases.c: the target cases of 5.6, the guards of 5.8, the
#   owner-pending restores, progress and time remaining, Maintain.
# - test_tire_parity.c: the reference model's transcripts on both
#   bindings (tools/ec_kind_parity.py tire) replayed byte for byte.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_act_tire_tests)

target_sources(app PRIVATE
  src/fixture.c
  src/test_tire_vectors.c
  src/test_tire_cases.c
  src/test_tire_parity.c
  ../../src/profiles/radiant_act_tire.c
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
  CONFIG_RADIANT_ACT_TIRE=1
  # the reference model's queues are unbounded (as in ../act)
  RADIANT_ACT_TAGGED_Q=1024u
  RADIANT_ACT_PUBLIC_Q=1024u
  RADIANT_ACT_REPEAT_Q=512u
  RADIANT_BLE_ECOMP_LINKS=16u
  RADIANT_BLE_ECOMP_QUEUE=128u
)
