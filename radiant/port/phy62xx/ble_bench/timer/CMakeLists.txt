# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(ble_answer_timer)
target_sources(app PRIVATE src/main.c)

# The image that only listens (src/main.c, "listen").
option(TIMER_LISTEN "Send nothing; time other scanners' requests" OFF)
if(TIMER_LISTEN)
  target_compile_definitions(app PRIVATE TIMER_LISTEN)
endif()

# The trainer to ask: its device number, which its address carries.
set(TIMER_TRAINER_NUMBER "" CACHE STRING "Like 23199; empty: the default number")
# Not if(TIMER_TRAINER_NUMBER): a 0 would count as "not given" and ask for the
# default trainer.
if(NOT "${TIMER_TRAINER_NUMBER}" STREQUAL "")
  if(NOT "${TIMER_TRAINER_NUMBER}" MATCHES "^[1-9][0-9]*$" OR
     "${TIMER_TRAINER_NUMBER}" GREATER 65535)
    message(FATAL_ERROR "TIMER_TRAINER_NUMBER: 1 to 65535, with no 0 in front")
  endif()
  target_compile_definitions(app PRIVATE TIMER_TRAINER_NUMBER=${TIMER_TRAINER_NUMBER})
endif()

# The board that checks the ruler: one of ours with a Zephyr Bluetooth sample,
# by the random address it prints at start.
set(TIMER_CHECK_ADDR "" CACHE STRING "Like C0:11:22:33:44:55")
if(TIMER_CHECK_ADDR)
  if(NOT TIMER_CHECK_ADDR MATCHES "^[0-9A-Fa-f][0-9A-Fa-f](:[0-9A-Fa-f][0-9A-Fa-f])+$")
    message(FATAL_ERROR "TIMER_CHECK_ADDR: six hex bytes with colons")
  endif()
  string(REPLACE ":" ";" _bytes "${TIMER_CHECK_ADDR}")
  list(LENGTH _bytes _n)
  if(NOT _n EQUAL 6)
    message(FATAL_ERROR "TIMER_CHECK_ADDR: six hex bytes with colons")
  endif()
  list(REVERSE _bytes)
  list(TRANSFORM _bytes PREPEND "0x")
  list(JOIN _bytes "," _bytes)
  target_compile_definitions(app PRIVATE "TIMER_CHECK_BYTES=${_bytes}")
endif()
