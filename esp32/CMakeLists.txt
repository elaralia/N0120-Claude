# ESP-IDF project: Claude bridge for the M5Stack Stamp-S3Bat (ESP32-S3) with
# the Stamp-AddOn Cam3660. See ../docs/esp32-stamp.md.
#
#   . $IDF_PATH/export.sh          # ESP-IDF v5.4 or newer
#   idf.py build                   # target esp32s3 comes from sdkconfig.defaults
#   idf.py -p /dev/ttyACM0 flash   # board in download mode (hold PWR until green)
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# One number for every release, compared by updates over Wi-Fi (main/ota.c).
file(STRINGS ${CMAKE_CURRENT_LIST_DIR}/build_number.txt BRIDGE_BUILD LIMIT_COUNT 1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/build_number.txt)
set(PROJECT_VER "${BRIDGE_BUILD}")
project(claude_esp32)
