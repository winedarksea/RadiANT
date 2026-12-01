# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(smart_trainer_node_test)

set(R ../../../../radiant)
target_sources(app PRIVATE
  main.c
  ../../src/main.c
  ../../src/trainer_equip.c
  ../../src/trainer_cmd.c
  ../../src/trainer_logic.c
  ${R}/src/profiles/radiant_profile_fec_tx.c
  ${R}/src/profiles/radiant_profile_fec_inbox.c
  ${R}/src/profiles/radiant_profile_sched.c
  ${R}/src/profiles/radiant_profile_schedule.c
  ${R}/src/profiles/radiant_profile_telemetry.c
  ${R}/src/profiles/radiant_profile_bits.c
  ${R}/src/profiles/radiant_profile_common.c
  ${R}/src/profiles/radiant_profile_handoff.c
)
set_source_files_properties(../../src/main.c PROPERTIES COMPILE_DEFINITIONS main=smart_trainer_main)
target_include_directories(app PRIVATE ../../src ../../../common ${R}/include)
target_compile_definitions(app PRIVATE
  CONFIG_SMART_TRAINER_DEVICE_NUMBER=4245
  CONFIG_SMART_TRAINER_LOG_LEVEL=3
  CONFIG_SMART_TRAINER_CAP_ERG=1
  CONFIG_SMART_TRAINER_MIN_POWER_W=0
  CONFIG_SMART_TRAINER_MAX_POWER_W=2000
)
if(TEST_PROVENANCE)
  target_compile_definitions(app PRIVATE
    CONFIG_RADIANT_SEC_PROVENANCE=1
    CONFIG_PROV_GLUE_BUILD_ID=0
    CONFIG_RADIANT_SEC_PROVENANCE_FEC_BUDGET=4
    CONFIG_RADIANT_SEC_PROVENANCE_FEC_FLOOR_T=1
  )
  target_sources(app PRIVATE ${R}/src/profiles/radiant_profile_energy.c)
endif()
