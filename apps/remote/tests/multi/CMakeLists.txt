# SPDX-License-Identifier: Apache-2.0
#
# apps/remote/tests/multi - the multi-component pod's kernel-free half
# (src/rm_multi.c over src/rm_link.c) on native_sim: the routing rule
# against tools/gen_lever_route_vectors.py's vectors (route_vectors.h), and
# the routes over two restored pairings with the radiant module's
# controller compiled unmodified. Reached by the ztest job's
# `-T app/apps/remote/tests`.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remote_multi_tests)

set(radiant ../../../../radiant)
target_sources(app PRIVATE
  src/main.c
  ../../src/rm_link.c
  ../../src/rm_multi.c
  ${radiant}/src/profiles/radiant_profile_actuator.c
  ${radiant}/src/profiles/radiant_act_auth.c
  ${radiant}/src/profiles/radiant_act_controller.c
  ${radiant}/src/radiant_sec_aes.c
  ${radiant}/src/ext/radiant_x25519.c
)
target_include_directories(app PRIVATE ${radiant}/include ../../src ../../../common)
target_compile_definitions(app PRIVATE
  CONFIG_RADIANT_SEC=1
  CONFIG_RADIANT_SEC_PAIRING_X25519=1
  CONFIG_RADIANT_SEC_X25519=1
  CONFIG_RADIANT_ACT_SLOTS=8
  CONFIG_REMOTE_QUIET_LEVER=1
)
