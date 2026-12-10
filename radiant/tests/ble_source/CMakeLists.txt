# SPDX-License-Identifier: Apache-2.0
#
# radiant/tests/ble_source - radiant_ble_source (a BLE fitness sensor onto
# the sample bus) and radiant_zbus_sink, on native_sim with no Bluetooth host.
#
# The source's claim is that a BLE sensor posts what its ANT+ twin posts, so
# every case feeds the same reading down two paths - the BLE notification
# through the source, and the ANT+ page an equivalent ANT+ sensor would send
# through the ANT+ adapter directly - and compares the samples field by field,
# then checks the values themselves.
#
# The module sources are compiled unmodified, as radiant/CMakeLists.txt
# compiles them into an image; radiant itself is not loaded as a module, so
# the Kconfig-sized constants take the files' own defaults.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_ble_source_tests)

target_sources(app PRIVATE
  src/test_ble_source.c
  src/test_zbus_sink.c
  ../../src/ble/radiant_ble_source.c
  ../../src/ble/radiant_ble_decode.c
  ../../src/bridge/radiant_bridge.c
  ../../src/bridge/radiant_binding.c
  ../../src/bridge/radiant_hr_adapter.c
  ../../src/bridge/radiant_power_adapter.c
  ../../src/bridge/radiant_bsc_adapter.c
  ../../src/bridge/radiant_zbus_sink.c
  ../../src/profiles/radiant_profile_bsc.c
  ../../src/profiles/radiant_profile_fec.c
  ../../src/profiles/radiant_profile_power_decode.c
)
target_include_directories(app PRIVATE ../../include)
zephyr_linker_sources(SECTIONS ../../src/bridge/radiant_bridge_sections.ld)
