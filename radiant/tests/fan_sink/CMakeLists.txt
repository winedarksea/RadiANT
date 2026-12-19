# SPDX-License-Identifier: Apache-2.0
#
# radiant/tests/fan_sink - the bridge's RadiANT fan sink
# (radiant/src/bridge/radiant_fan_sink.c, docs/radiant-bridge.md section 8.4a)
# end to end: the sample bus, the rule evaluator, the sink, the controller
# (radiant_act_controller.c) and a real fan (radiant_act_fan.c on
# radiant_act_core.c), joined by a simulated channel that a test can cut in
# either direction. Every file is compiled unmodified, as radiant/CMakeLists.txt
# compiles it.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_fan_sink_tests)

target_sources(app PRIVATE
  src/test_fan_sink.c
  ../../src/bridge/radiant_fan_sink.c
  ../../src/bridge/radiant_bridge.c
  ../../src/bridge/radiant_binding.c
  ../../src/bridge/radiant_rules.c
  ../../src/bridge/radiant_hr_profile.c
  ../../src/profiles/radiant_act_controller.c
  ../../src/profiles/radiant_act_fan.c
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
  CONFIG_RADIANT_BRIDGE_FAN_SINK=1
  # radiant_rules.c's per-output switches (radiant/Kconfig defaults)
  CONFIG_RADIANT_BRIDGE_RULES_OUT_WORN=1
  CONFIG_RADIANT_BRIDGE_RULES_OUT_ACTIVE=1
  CONFIG_RADIANT_BRIDGE_RULES_OUT_AT_REST=1
  CONFIG_RADIANT_BRIDGE_RULES_OUT_ZONE2=1
  CONFIG_RADIANT_BRIDGE_RULES_OUT_ZONE3=1
  CONFIG_RADIANT_BRIDGE_RULES_OUT_IN_USE=1
)
# RADIANT_SINK_DEFINE()'s iterable section (see the fragment's header).
zephyr_linker_sources(SECTIONS "${CMAKE_CURRENT_SOURCE_DIR}/../../src/bridge/radiant_bridge_sections.ld")
