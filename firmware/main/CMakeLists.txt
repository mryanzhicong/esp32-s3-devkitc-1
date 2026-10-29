idf_component_register(
    SRCS "wifi_manager.cpp" "app_main.cpp" "display_ui.cpp" "gfx_canvas.cpp"
         "sensors.cpp" "network_services.cpp" "microphone.cpp"
         "audio_output.cpp" "device_logs.cpp"
         "rgb_light.cpp" "voice_assistant.cpp" "voice_ws.cpp" "resource_monitor.cpp"
    INCLUDE_DIRS "."
    REQUIRES esp_lcd esp_driver_spi esp_driver_gpio esp_driver_i2c esp_driver_rmt
             esp_driver_i2s esp_wifi esp_netif esp_event nvs_flash
             esp_http_client cjson mbedtls lwip esp_timer esp_rom heap
             app_update bootloader_support spi_flash esp_partition esp_http_server esp_websocket_client
)
