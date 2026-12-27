# SPDX-License-Identifier: Apache-2.0
#
# The UART transport's transmit side (apps/common/ant_uart_transport.c) on
# Zephyr's emulated UART, which stops taking bytes when nobody reads them.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(uart_tx_test)

target_sources(app PRIVATE
  src/main.c
  ../../../common/ant_uart_transport.c
)
target_include_directories(app PRIVATE
  ../../../common
)
