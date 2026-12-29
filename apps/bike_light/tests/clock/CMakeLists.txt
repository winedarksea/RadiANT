# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(bike_light_clock)

target_sources(app PRIVATE src/main.c src/glue.c src/net.c src/group.c src/duty.c src/slot.c
  src/button.c src/devnum.c)
target_include_directories(app PRIVATE ../../src ../../../../radiant/include)
# light_glue.h runs radiant_light_master: the light and what it links against.
target_sources(app PRIVATE
  ../../../../radiant/src/profiles/radiant_light_master.c
  ../../../../radiant/src/profiles/radiant_light_sync.c
  ../../../../radiant/src/profiles/radiant_light_beacon.c
  ../../../../radiant/src/profiles/radiant_profile_light.c
  ../../../../radiant/src/profiles/radiant_profile_common.c
  ../../../../radiant/src/profiles/radiant_profile_bits.c
  # light_devnum.h: which numbers are hard to receive.
  ../../../../radiant/src/radiant_frame.c
)
