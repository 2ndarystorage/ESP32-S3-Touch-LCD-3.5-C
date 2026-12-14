# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

set(GADGET_SRCS
    "main.c"
    "app.c"
    "ble_server.c"
    "ble_basic.c"
    "ble_central.c"
    "ble_client.c"
    "ble_commands.c"
    "ble_coex.c"
    "pipeline_bench.cpp"
    "ghash32.c"
    "fast_gcm.c"
    "wifi_mgr.c"
    "wifi_known.c"
    "identity.c"
    "sdk_token_console.c"
    "settings_console.c"
    "config_store.c"
    "vm_api.c"
    "diagnostic_log.c"
    "link_events.c"
    "link_probe.c"
    "stack_monitor.c"
    "bug_report.c"
    "ota.c"
    "image_fetch.c"
    "../avatar/happy_anim.c"
    "pixel_font.c"
    "button.c"
    "tunnel_netif.c"
    "net_discovery.c"
    "noise_control.cpp"
    "noise_tunnel.cpp"
    "link_pairing.c"
    "pairing_signer_policy.c"
    "pairing_transcript.c"
    "factory_test.c"
)

set(GADGET_REQUIRES
    nvs_flash
    muse_wakeword
    network_proxy
    esp_wifi
    esp_event
    esp_netif
    esp_http_client
    esp_http_server
    esp_https_ota
    app_update
    esp_app_format
    esp-tls
    noise_core
    product_info
    bt
    esp_psram
    esp_coex
    driver
    esp_adc
    esp_driver_gpio
    esp_driver_i2c
    esp_driver_ledc
    esp_driver_spi
    esp_driver_uart
    esp_driver_usb_serial_jtag
    esp_lcd
    lwip
    mbedtls
    efuse
    muse
    # WebAssembly apps (CONFIG_MUSE_WASM_APPS); without them it builds nothing.
    muse_apps
    # The M5Stack CoreMatrix's board support; it builds nothing on other boards.
    m5stack_corematrix
    # Photo receive's SD card stack (CONFIG_HOMEHUB_PHOTO_RX). Requirements
    # are resolved before the configuration is loaded, so these are
    # unconditional like the ones above; unused code is not linked.
    fatfs
    esp_driver_sdmmc
    sdmmc
    # MP3 decoding for the music player (CONFIG_HOMEHUB_MEDIA_HUB).
    # Unconditional like the SD stack above; unused code is not linked.
    minimp3
    # The voice board's. Requirements are resolved before the configuration
    # is loaded, so this is unconditional; unused code is not linked.
    esp_driver_i2s
    esp_driver_pcnt
)

if(CONFIG_HOMEHUB_XIAO_SENSE_CAMERA)
    list(APPEND GADGET_SRCS "xiao_sense_camera.c")
endif()

if(CONFIG_HOMEHUB_WAVESHARE_CAMERA)
    list(APPEND GADGET_SRCS "waveshare_camera.c" "camera_avi.c" "sd_gallery.c")
endif()

if(CONFIG_HOMEHUB_ESP32_CAMERA)
    list(APPEND GADGET_REQUIRES esp32-camera espressif__esp_new_jpeg)
endif()

# E-paper has its own status screen in place of led_status.c, with
# a per-panel driver behind epd_panel.h; so does a 16x16 LED matrix, which
# the board supplies as an esp_lcd panel.
if(CONFIG_HOMEHUB_LED_MATRIX)
    list(APPEND GADGET_SRCS "matrix_status.c")
elseif(CONFIG_HOMEHUB_LED_BACKEND_RETERMINAL_UC8179)
    list(APPEND GADGET_SRCS "epaper_status.c" "epd_uc8179.c" "reterminal_battery.c")
elseif(CONFIG_HOMEHUB_LED_BACKEND_RETERMINAL_SPECTRA6)
    list(APPEND GADGET_SRCS "epaper_status.c" "epd_spectra6.c" "reterminal_battery.c")
elseif(CONFIG_HOMEHUB_LED_BACKEND_RETERMINAL_IT8951)
    list(APPEND GADGET_SRCS "epaper_status.c" "epd_it8951.c" "reterminal_battery.c")
elseif(CONFIG_HOMEHUB_LED_BACKEND_STICKY_SSD1677)
    list(APPEND GADGET_SRCS "epaper_status.c" "epd_ssd1677.c")
elseif(CONFIG_HOMEHUB_LED_BACKEND_WAVESHARE_SSD1681)
    list(APPEND GADGET_SRCS "epaper_status.c" "epd_ssd1681.c")
elseif(CONFIG_HOMEHUB_LED_BACKEND_WAVESHARE_EPD154G)
    list(APPEND GADGET_SRCS "epaper_status.c" "epd_154g.c")
else()
    list(APPEND GADGET_SRCS "led_status.c")
endif()

if(CONFIG_MUSE_ENABLED)
    list(APPEND GADGET_SRCS "muse_glue.c")
endif()

if(CONFIG_MUSE_BOARD_WAVESHARE_S3_LCD_35)
    list(APPEND GADGET_SRCS "waveshare_clock.c" "waveshare_ota.c")
    list(APPEND GADGET_EMBED_TXT "waveshare_ota.html" "waveshare_ota_web.js")
endif()

if(CONFIG_HOMEHUB_VOICEVOX)
    list(APPEND GADGET_SRCS "voicevox.c")
endif()

if(CONFIG_HOMEHUB_NEWS_VIEW)
    list(APPEND GADGET_SRCS "news_view.c")
endif()

if(CONFIG_HOMEHUB_WEATHER)
    list(APPEND GADGET_SRCS "weather.c")
endif()

if(CONFIG_HOMEHUB_PHOTO_RX)
    list(APPEND GADGET_SRCS "photo_rx.c")
    if(NOT CONFIG_HOMEHUB_EPAPER_I2C_CHAT)
        # SNTP time sync for the photo frame's clock: epaper_clock.c
        # carries the esp_netif_sntp setup photo_rx_start() starts.
        # The e-paper chat feature compiles the file itself when it
        # is enabled, so only add it when it does not.
        list(APPEND GADGET_SRCS "epaper_clock.c")
    endif()
endif()

if(CONFIG_HOMEHUB_MEDIA_HUB)
    # The media hub (waveshare-gadget-media project): orientation
    # from the IMU, the MP3 player (components/minimp3), the speech
    # feeder shared by the news read-aloud and the text reader, the
    # reader itself and the voice-note translator. The video player,
    # the hourglass timer and the rotated photo display live in
    # photo_rx.c behind the same gate.
    list(APPEND GADGET_SRCS "orientation.c" "music_player.c"
         "speech_feed.c" "reader.c" "translate.c" "power_idle.c")
endif()

# image_fetch.c: the P4 has no JPEG decoder in ROM, so it uses the peripheral.
# Kconfig is not loaded yet when requirements expand.
if(IDF_TARGET STREQUAL "esp32p4")
    list(APPEND GADGET_REQUIRES esp_driver_jpeg)
endif()

if(CONFIG_HOMEHUB_LED_BACKEND_DEVKIT_GPIO27 OR CONFIG_HOMEHUB_LED_BACKEND_VOICE_RING OR CONFIG_HOMEHUB_LED_BACKEND_RESPEAKER_LITE)
    list(APPEND GADGET_REQUIRES led_strip)
endif()

if(CONFIG_HOMEHUB_LED_BACKEND_CYD_ILI9341)
    list(APPEND GADGET_REQUIRES esp_lcd_ili9341)
endif()

if(CONFIG_HOMEHUB_LED_BACKEND_WAVESHARE_S3_ST7796)
    list(APPEND GADGET_REQUIRES esp_lcd_st7796)
endif()

if(CONFIG_HOMEHUB_SENSECAP_SENSORS)
    list(APPEND GADGET_SRCS "sensecap_sensors.c")
endif()
if(CONFIG_HOMEHUB_RETERMINAL_SHT4X)
    list(APPEND GADGET_SRCS "reterminal_sht4x.c")
endif()
if(CONFIG_HOMEHUB_WAVESHARE_154G_SHTC3)
    list(APPEND GADGET_SRCS "waveshare_154g_shtc3.c")
endif()

if(CONFIG_HOMEHUB_VOICE_BOARD_XIAO_SENSE)
    list(APPEND GADGET_SRCS "xiao_tts.c" "xiao_tts_google.c" "xiao_reader_api.c" "xiao_ble_speech.c")
endif()

if(CONFIG_HOMEHUB_EPAPER_JD7601)
    list(APPEND GADGET_SRCS "epaper_jd7601.c")
endif()

# Crescent e-Paper I2C module as a chat-log display (orthogonal to the
# status LED backend): SC18IS602B bridge + 1.54" panel + chat renderer.
if(CONFIG_HOMEHUB_EPAPER_I2C_CHAT)
    list(APPEND GADGET_SRCS
        "epaper_sc18is602.c"
        "epaper_epd154.c"
        "epaper_chat.c"
        "epaper_clock.c"
    )
endif()

if(CONFIG_HOMEHUB_VOICE)
    list(APPEND GADGET_SRCS
        "voice.c"
        "voice_muse_chat.c"
        "voice_player.c"
    )
    include("voice_board_select.cmake")
endif()

idf_component_register(
    SRCS ${GADGET_SRCS}
    INCLUDE_DIRS "."
    PRIV_INCLUDE_DIRS "../avatar"
    EMBED_TXTFILES ${GADGET_EMBED_TXT}
    REQUIRES ${GADGET_REQUIRES}
)

# device.guide's Markdown, embedded as muse_device_guide_md (NUL-terminated).
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/device_guide.cmake")
idf_build_get_property(gadget_project_dir PROJECT_DIR)
muse_device_guide_assemble("${CMAKE_CURRENT_BINARY_DIR}/muse_device_guide.md" "${gadget_project_dir}")
target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_BINARY_DIR}/muse_device_guide.md" TEXT)

# fast_gcm.c takes over ESP-IDF's one-shot AES-GCM entry points (PSA's AES-GCM
# driver calls them across archives, so the linker can redirect them).
if(CONFIG_HOMEHUB_FAST_GCM)
    # -u pulls fast_gcm.o out of libmain: nothing else in main references it,
    # and the references the wrap creates come from later archives.
    target_link_libraries(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=esp_aes_gcm_crypt_and_tag"
        "-Wl,--wrap=esp_aes_gcm_auth_decrypt"
        "-Wl,-u,__wrap_esp_aes_gcm_crypt_and_tag"
        "-Wl,-u,__wrap_esp_aes_gcm_auth_decrypt")
endif()

# ble_coex.c sits between the BLE controller and the coexistence scheduler
# (both in prebuilt archives, so the linker can redirect the calls).
if(CONFIG_HOMEHUB_BLE_COEX)
    target_link_libraries(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=coex_schm_status_bit_set"
        "-Wl,--wrap=coex_schm_status_bit_clear"
        "-Wl,-u,__wrap_coex_schm_status_bit_set"
        "-Wl,-u,__wrap_coex_schm_status_bit_clear")
endif()
