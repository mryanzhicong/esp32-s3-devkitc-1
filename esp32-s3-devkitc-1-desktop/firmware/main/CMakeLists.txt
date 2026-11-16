idf_component_register(
    SRCS "app_main.cpp"
         "app/controller.cpp" "app/settings.cpp" "input/encoder.cpp"
         "display/display.cpp" "display/screen.cpp" "display/canvas.cpp"
         "display/pages/drawing.cpp" "display/pages/home.cpp"
         "display/pages/voice.cpp" "display/pages/indoor_dial.cpp"
         "display/pages/indoor_scales.cpp" "display/pages/weather.cpp"
         "display/pages/device.cpp" "display/pages/resources.cpp"
         "display/pages/logs.cpp" "display/pages/settings.cpp"
         "devices/sht41.cpp" "devices/rgb_light.cpp"
         "devices/i2c_bus.cpp" "devices/ds3231.cpp"
         "network/network.cpp" "network/wifi.cpp" "network/provisioning.cpp"
         "network/clock.cpp" "network/weather.cpp"
         "audio/microphone.cpp" "audio/speaker.cpp"
         "voice/assistant.cpp" "voice/http_transport.cpp" "voice/ws_transport.cpp"
         "diagnostics/resources.cpp" "diagnostics/device_logs.cpp" "diagnostics/performance.cpp"
         "diagnostics/logging.cpp"
    INCLUDE_DIRS "."
    REQUIRES esp_lcd esp_driver_spi esp_driver_gpio esp_driver_i2c esp_driver_rmt
             esp_driver_i2s esp_wifi esp_netif esp_event nvs_flash
             esp_http_client cjson mbedtls lwip esp_timer esp_rom heap
             app_update bootloader_support spi_flash esp_partition esp_http_server esp_websocket_client
)

# Compile business DEBUG calls while leaving SDK logging verbosity unchanged.
target_compile_definitions(${COMPONENT_LIB} PRIVATE LOG_LOCAL_LEVEL=ESP_LOG_DEBUG)

# Reconfigure when the optional local configuration appears or disappears.
file(GLOB device_private_config CONFIGURE_DEPENDS "${PROJECT_DIR}/config.h")
if(device_private_config)
    set(device_configured 1)
else()
    set(device_configured 0)
endif()
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    "FIRMWARE_LOCAL_CONFIG=${device_configured}")

# Compile-time regression checks are built but never linked into the image.
add_library(firmware_logic_checks OBJECT "../tests/test_logic.cpp")
target_include_directories(firmware_logic_checks PRIVATE ".")
target_compile_features(firmware_logic_checks PRIVATE cxx_std_17)
