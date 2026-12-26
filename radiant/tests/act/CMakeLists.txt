# SPDX-License-Identifier: Apache-2.0
#
# radiant/tests/act - the Equipment Component Service's kernel-free C on
# native_sim: the codecs (radiant_profile_actuator.c), the keys and tags
# (radiant_act_auth.c), the component core (radiant_act_core.c) and the
# controller side (radiant_act_controller.c), compiled unmodified as
# radiant/CMakeLists.txt compiles them, with radiant_sec's software AES and
# the clean-room X25519.
#
# - test_act_vectors.c: every vector of tests/vectors/ecomp/common.json
#   (generated header, tools/gen_ecomp_c_vectors.py), section 28's included.
# - test_act_core.c: the core against the controller, end to end.
# - test_act_rulings.c: the owner rulings of 2026-12-19 (page 48 trust,
#   the communication-loss keep-alive).
# - test_act_pairing_build.c: the RADIANT_SEC split: this suite is built as
#   a pairing build is (RADIANT_ACT_PAIRING with the primitives alone, no
#   RADIANT_SEC), and the exchange and the pairer are there.
# - test_act_parity.c: the reference model's transcripts
#   (tools/ec_core_parity.py) replayed byte for byte.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_act_tests)

target_sources(app PRIVATE
  src/test_kind.c
  src/test_act_vectors.c
  src/test_act_core.c
  src/test_act_fixes.c
  src/test_act_rulings.c
  src/test_act_pairing_build.c
  ../../src/profiles/radiant_profile_actuator.c
  ../../src/profiles/radiant_act_auth.c
  ../../src/profiles/radiant_act_core.c
  ../../src/profiles/radiant_act_controller.c
  ../../src/radiant_sec_aes.c
  ../../src/ext/radiant_x25519.c
)
target_include_directories(app PRIVATE ../../include src)
target_compile_definitions(app PRIVATE
  CONFIG_RADIANT_SEC_CRYPTO=1
  CONFIG_RADIANT_SEC_X25519=1
  CONFIG_RADIANT_ACT_PAIRING=1
  CONFIG_RADIANT_ACT_SLOTS=8
)
# radiant.act.sec_lock: as in an image that also has channel security.
if(RADIANT_ACT_SEC_LOCK)
  target_sources(app PRIVATE src/test_act_sec_lock.c)
  target_compile_definitions(app PRIVATE CONFIG_RADIANT_ACT_SEC_LOCK=1)
endif()
# The reference model's queues are unbounded; the parity replay needs
# room for what the model holds (the core counts any overflow, and
# test_act_parity.c asserts there was none). RADIANT_ACT_PRODUCTION_QUEUES
# (radiant.act.production_queues) builds the rest at the header's own sizes.
if(NOT RADIANT_ACT_PRODUCTION_QUEUES)
  target_sources(app PRIVATE src/test_act_parity.c)
  target_compile_definitions(app PRIVATE
    RADIANT_ACT_TAGGED_Q=1024u
    RADIANT_ACT_PUBLIC_Q=1024u
    RADIANT_ACT_REPEAT_Q=512u
  )
endif()
