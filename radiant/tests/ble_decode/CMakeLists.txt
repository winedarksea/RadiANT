# SPDX-License-Identifier: Apache-2.0
#
# radiant/tests/ble_decode - the receiver-side decoders for the SIG fitness
# measurement characteristics (HRS 0x2A37, CPS 0x2A63, CSC 0x2A5B, RSC 0x2A53,
# FTMS 0x2ACD to 0x2AD2) on native_sim with no Bluetooth stack.
#
# Two kinds of case per characteristic:
#   - hand-built spec vectors, including the flag combinations our own
#     encoders never emit but a foreign device may (every optional field,
#     truncation at every byte, RFU bits, trailing bytes);
#   - encode -> decode round trips against the module's own encoder. Today
#     only HRS has one in the module (radiant_ble_hrs_encode.c); the CPS,
#     CSCS, RSCS and FTMS data encoders join the ROUND TRIP section of their
#     test file, and their sources this list, as they land.
#
# The module source files are compiled unmodified, exactly as
# radiant/CMakeLists.txt compiles them into an image.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_ble_decode_tests)

target_sources(app PRIVATE
  src/test_decode_hrs.c
  src/test_decode_cps.c
  src/test_decode_csc_rsc.c
  src/test_decode_ftms.c
  src/test_decode_ftms_machines.c
  src/test_decode_robust.c
  src/test_roundtrip_ftms.c
  ../../src/ble/radiant_ble_decode.c
  ../../src/ble/radiant_ble_ftms_data.c
  ../../src/ble/radiant_ble_hrs_encode.c
)
target_include_directories(app PRIVATE ../../include)
