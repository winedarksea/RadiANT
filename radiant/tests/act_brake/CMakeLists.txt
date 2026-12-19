# SPDX-License-Identifier: Apache-2.0
#
# radiant/tests/act_brake - the brake kind (src/profiles/radiant_act_brake.c,
# docs/radiant-future-components.md section 3) on the component core, on
# native_sim, compiled unmodified as radiant/CMakeLists.txt compiles them.
#
# - test_brake.c: the section 3 cases and the brake traces, written out.
# - test_brake_vectors.c: every vector of tests/vectors/ecomp/brake.json and
#   the brake byte strings of its traces (generated header,
#   tools/gen_ecomp_kind_vectors.py brake).
# - test_brake_parity.c: the reference model's brake transcripts
#   (tools/ec_kind_parity.py brake) replayed byte for byte.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_act_brake_tests)

target_sources(app PRIVATE
  src/test_brake.c
  src/test_brake_vectors.c
  src/test_brake_parity.c
  ../../src/profiles/radiant_profile_actuator.c
  ../../src/profiles/radiant_act_auth.c
  ../../src/profiles/radiant_act_core.c
  ../../src/profiles/radiant_act_brake.c
  ../../src/radiant_sec_aes.c
  ../../src/ext/radiant_x25519.c
)
target_include_directories(app PRIVATE ../../include src)
target_compile_definitions(app PRIVATE
  CONFIG_RADIANT_SEC=1
  CONFIG_RADIANT_SEC_PAIRING_X25519=1
  CONFIG_RADIANT_SEC_X25519=1
  CONFIG_RADIANT_ACT_SLOTS=8
  # The reference model's queues are unbounded; the parity replay needs
  # room for what the model holds (the core and the kind count an
  # overflow, and test_brake_parity.c asserts there was none).
  RADIANT_ACT_TAGGED_Q=1024u
  RADIANT_ACT_PUBLIC_Q=1024u
  RADIANT_ACT_REPEAT_Q=512u
  RADIANT_ACT_BRAKE_SUMMARIES=64u
)
