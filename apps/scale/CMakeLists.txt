# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)

include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/radiant_backend.cmake")
radiant_select_backend("${CMAKE_CURRENT_SOURCE_DIR}/../../radiant" "nrf" RADIANT_BACKEND_CONF)
set(scale_backend_conf "${CMAKE_CURRENT_BINARY_DIR}/scale_backend.conf")
file(WRITE "${scale_backend_conf}"
"# Generated from -DRADIANT_BACKEND. Do not edit.\nCONFIG_RADIANT=y\nCONFIG_RADIANT_ANT_API=y\n${RADIANT_BACKEND_CONF}\n")
list(APPEND EXTRA_CONF_FILE "${scale_backend_conf}")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_scale)
radiant_assert_backend("scale")

target_sources(app PRIVATE src/main.c)
if(CONFIG_SCALE_BLE)
  target_sources(app PRIVATE src/scale_ble.c)
endif()
include("${CMAKE_CURRENT_SOURCE_DIR}/../common/sources.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/radiant_workq_stack.cmake")
target_sources(app PRIVATE
  ../../radiant/src/profiles/radiant_profile_bits.c
  ../../radiant/src/profiles/radiant_profile_common.c
  ../../radiant/src/profiles/radiant_profile_scale.c
)

if(CONFIG_RADIANT_SEC_PROVENANCE)
  if(CONFIG_DEVMEM_SHELL)
    message(FATAL_ERROR "scale: provenance images require CONFIG_DEVMEM_SHELL=n (ruling R152).")
  endif()
  target_sources(app PRIVATE
    ../../radiant/src/node/radiant_node_nvm_settings.c
    ../../radiant/src/profiles/radiant_profile_provenance_scale.c
    src/scale_provenance.c
  )
endif()
