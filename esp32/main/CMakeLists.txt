# The calculator-facing logic and every pure module are compiled straight from
# ../../pico/src (shared with the Pico 2 W firmware); this directory only holds
# the ESP32-S3 implementations of the board interfaces.
set(CORE ${CMAKE_CURRENT_LIST_DIR}/../../pico/src)

idf_component_register(
    SRCS
        main.c
        link_uart.c         # link.h        : framed UART to the calculator
        net_wifi.c          # wifi.h        : ESP-IDF Wi-Fi STA
        api_client.c        # claude_api.h  : esp_http_client + CA bundle
        cam_esp.c           # camera.h      : esp32-camera, OV3660
        pm1.c               # M5PM1 power chip: charging, WAKE pin, shutdown
        gallery.c           # gallery.h     : saved photos for the Photos app
        xkcd.c              # xkcd.h        : comics for the xkcd app
        png_decode.c        # PNG -> pixels for xkcd.c
        ext.c               # ext.h: the Stamp's own calculator messages
        web.c               #   web requests written by the calculator
        ota.c               #   firmware updates over Wi-Fi
        certs.c             #   certificates the user added
        store.c             # NVS for the API key / Wi-Fi credentials
        status_led.c        # WS2812 NeoPixel status indicator
        probe_usb.c         # USB probe mode: CMSIS-DAP v2 + CDC UART
        compat_gpio.c       # pico-sdk shims for swd.c
        free_dap/dap.c      # CMSIS-DAP core (BSD-3, vendored)
        ${CORE}/bridge.c
        ${CORE}/swd.c
        ${CORE}/swd_bringup.c
        ${CORE}/sse_parse.c
        ${CORE}/claude_body.c
        ${CORE}/base64.c
        ${CORE}/cam_preview.c
    # ../../pico/src is deliberately NOT an include dir: it holds the Pico's
    # lwipopts.h / mbedtls_config.h, which would shadow ESP-IDF's own. Files
    # here include the shared headers by relative path instead.
    INCLUDE_DIRS "." "compat" "free_dap" "../../shared"
    REQUIRES esp_wifi esp_netif esp_event nvs_flash esp_http_client mbedtls
             esp_driver_uart esp_driver_gpio esp_driver_i2c esp_timer esp_psram
             esp_partition json esp-tls app_update bootloader_support
             esp_app_format esp_pm espcoredump esp_eth
)

# board.h (pins) is force-included first everywhere, so the shared swd.c picks
# up these SWD pins instead of the Pico's defaults; bridge.c gets the camera.
target_compile_options(${COMPONENT_LIB} PRIVATE
    -include ${CMAKE_CURRENT_LIST_DIR}/board.h)
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    WITH_CAMERA=1
    WITH_GALLERY=1
    WITH_LIVE=1
    WITH_XKCD=1
    WITH_EXT=1
    BRIDGE_LOG_PREFIX="[esp32]")
