# SPDX-License-Identifier: Apache-2.0
#
# radiant/tests/act_shifting - the gear changer (src/profiles/
# radiant_act_shifting.c, docs/radiant-shifting.md) on the component core
# and its BLE binding, on native_sim, compiled unmodified as
# radiant/CMakeLists.txt compiles them.
#
# - test_shifting.c: the spec's cases one by one, and the scenarios of
#   tests/vectors/ecomp/traces/shifting.json written out.
# - test_shifting_vectors.c: every vector of tests/vectors/ecomp/
#   shifting.json and the gear changer byte strings of its traces
#   (generated header, tools/gen_ecomp_kind_vectors.py shifting), both
#   ways, RadiANT pages and GATT values.
# - test_shifting_parity.c: the reference model's gear changer transcripts
#   (tools/ec_kind_parity.py shifting) replayed byte for byte, RadiANT and
#   BLE.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_act_shifting_tests)

target_sources(app PRIVATE
  src/test_shifting.c
  src/test_shifting_vectors.c
  src/test_shifting_parity.c
  ../../src/profiles/radiant_act_shifting.c
  ../../src/ble/radiant_ble_ecomp_core.c
  ../../src/profiles/radiant_profile_actuator.c
  ../../src/profiles/radiant_act_auth.c
  ../../src/profiles/radiant_act_controller.c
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
  # The reference model's queues are unbounded; the parity replay needs
  # room for what the model holds (the core, the kind and the binding
  # count an overflow, and test_shifting_parity.c asserts there was none).
  RADIANT_ACT_TAGGED_Q=1024u
  RADIANT_ACT_PUBLIC_Q=1024u
  RADIANT_ACT_REPEAT_Q=512u
  RADIANT_BLE_ECOMP_LINKS=16u
  RADIANT_BLE_ECOMP_QUEUE=128u
)
