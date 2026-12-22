# SPDX-License-Identifier: Apache-2.0
#
# radiant/tests/act_strength - the Strength kind (radiant_act_strength.c,
# docs/radiant-strength.md) on the component core and the BLE binding, all
# compiled unmodified as radiant/CMakeLists.txt compiles them.
#
# - test_strength_vectors.c: every vector of tests/vectors/ecomp/
#   strength.json (generated header, tools/gen_strength_c_vectors.py),
#   pages and GATT values, encoded and decoded.
# - test_strength_cases.c: the spec's rules case by case (3.4-3.8, 4.5-4.7,
#   6.2).
# - test_strength_parity.c: the reference model's transcripts
#   (tools/ec_kind_parity.py) replayed byte for byte on both radios.
#
# With -DSTRENGTH_HISTORY=1 (radiant.act_strength.history) only
# test_strength_history.c: the stored history over BLE, at the queue sizes of
# a product and a full store of 64 attempts.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_act_strength_tests)

if(STRENGTH_HISTORY)
  target_sources(app PRIVATE src/test_strength_history.c)
else()
  target_sources(app PRIVATE
    src/test_strength_vectors.c
    src/test_strength_cases.c
    src/test_strength_parity.c
  )
  target_compile_definitions(app PRIVATE
    # the reference model's queues are unbounded (as in ../act)
    RADIANT_ACT_TAGGED_Q=1024u
    RADIANT_ACT_PUBLIC_Q=1024u
    RADIANT_ACT_REPEAT_Q=512u
    RADIANT_BLE_ECOMP_LINKS=16u
    # and the kind's schedule queues (a product's are sized for the declared
    # attempt rate; the transcripts run faster)
    RADIANT_STRENGTH_HEADS_Q=128u
    RADIANT_STRENGTH_SETS_Q=32u
    RADIANT_BLE_ECOMP_QUEUE=512u
  )
endif()

target_sources(app PRIVATE
  src/strength_fixture.c
  ../../src/profiles/radiant_act_strength.c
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
  CONFIG_RADIANT_ACT_STRENGTH=1
  CONFIG_RADIANT_ACT_STRENGTH_STORED_SETS=8
  CONFIG_RADIANT_ACT_STRENGTH_STORED_ATTEMPTS=64
)
