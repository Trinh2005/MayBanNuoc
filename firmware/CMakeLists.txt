# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(may_ban_nuoc)

# Lõi C thuần dùng chung với bộ test trên PC
target_include_directories(app PRIVATE ../core src)
target_sources(app PRIVATE
  ../core/vm_core.c
  src/main.c
  src/uart_in.c
  src/logger.c
  src/ui.c
  src/selftest.c
)

if(CONFIG_BOARD_NATIVE_SIM)
  # Chạy thử trên PC: phần cứng giả
  target_sources(app PRIVATE src/sim_hw.c)
else()
  # Kit BKIT ARM4
  target_sources(app PRIVATE src/keypad.c src/io.c src/storage.c src/lcd.c)
endif()
