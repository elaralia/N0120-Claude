# CMakeLists.txt — Raspberry Pi Pico W firmware for the Claude-over-Pico bridge.
#
# Build (see README.md for the full walk-through):
#   export PICO_SDK_PATH=/path/to/pico-sdk
#   mkdir build && cd build
#   cmake .. && make -j4
#   -> claude_pico.uf2  (drag onto the RPI-RP2 drive in BOOTSEL mode)
#
# Camera / vision variant (ArduCAM Mega on SPI0, Pico 2 W only; docs/camera.md):
#   cmake -DPICO_BOARD=pico2_w -DWITH_CAMERA=ON .. && make -j4

cmake_minimum_required(VERSION 3.13)

# Board: pick a CYW43 (Wi-Fi) board. Default is the Pico 2 W (RP2350): more SRAM
# and a faster M33 with an FPU, which makes the mbedTLS handshake to
# api.anthropic.com noticeably smoother than on the original Pico W (RP2040).
# Override for the older board with:  cmake -DPICO_BOARD=pico_w ..
# (pico2_w needs Pico SDK >= 2.0.0 and an RP2350-capable arm-none-eabi-gcc.)
set(PICO_BOARD pico2_w CACHE STRING "Board type (pico2_w or pico_w)")

option(WITH_CAMERA "Build the ArduCAM Mega camera/vision path" OFF)
if (WITH_CAMERA AND NOT PICO_BOARD STREQUAL "pico2_w")
  # The held JPEG (224 KB) + preview + mbedTLS/lwIP need the RP2350's 520 KB
  # SRAM; they do not fit an RP2040 (Pico W, 264 KB).
  message(FATAL_ERROR "WITH_CAMERA requires PICO_BOARD=pico2_w (got ${PICO_BOARD})")
endif()

# Pull in the Pico SDK (PICO_SDK_PATH must be set in the environment).
include(pico_sdk_import.cmake)

project(claude_pico C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

add_executable(claude_pico
    src/main.c
    src/bridge.c                # calculator message dispatcher (shared with ../esp32)
    src/link.c
    src/swd.c
    src/swd_bringup.c
    src/wifi.c
    src/claude_api.c
    src/sse_parse.c
    src/pico_mbedtls_compat.c   # bare-metal mbedtls_ms_time/mbedtls_time
)

# src/ holds board_config.h, lwipopts.h, mbedtls_config.h; ../shared holds the
# protocol + target headers shared with the calculator app.
target_include_directories(claude_pico PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/src
    ${CMAKE_CURRENT_LIST_DIR}/../shared
)

target_link_libraries(claude_pico
    pico_stdlib
    pico_cyw43_arch_lwip_threadsafe_background  # CYW43 + lwIP, background mode
    pico_lwip_mbedtls                           # lwIP altcp_tls <-> mbedTLS glue
    pico_mbedtls                                # mbedTLS itself
    hardware_uart
    hardware_gpio
    hardware_flash                              # reserved for optional key persistence
)

if (WITH_CAMERA)
  target_compile_definitions(claude_pico PRIVATE WITH_CAMERA=1)
  target_sources(claude_pico PRIVATE
      src/camera.c
      src/camera_arducam_mega.c
      src/cam_preview.c
      src/base64.c
      src/claude_body.c
  )
  target_link_libraries(claude_pico hardware_spi)
endif()

# Console on USB-CDC; uart0 left free (board_config.h uses it as a raw log pin).
pico_enable_stdio_usb(claude_pico 1)
pico_enable_stdio_uart(claude_pico 0)

# .uf2, .hex, .bin, .dis, map file.
pico_add_extra_outputs(claude_pico)
