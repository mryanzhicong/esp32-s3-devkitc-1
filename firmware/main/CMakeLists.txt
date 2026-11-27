# The management page is served gzip-compressed. Generate the archive at
# configure time so EMBED_FILES can resolve it without a separate build step.
set(web_page "${CMAKE_CURRENT_LIST_DIR}/web/index.html")
set(web_page_gzip "${CMAKE_CURRENT_LIST_DIR}/web/index.html.gz")
idf_build_get_property(python PYTHON)
if(NOT python)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    set(python "${Python3_EXECUTABLE}")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${web_page}")
execute_process(
    COMMAND "${python}" "${CMAKE_CURRENT_LIST_DIR}/web/gzip_page.py" "${web_page}" "${web_page_gzip}"
    RESULT_VARIABLE web_gzip_result
    ERROR_VARIABLE web_gzip_error)
if(web_gzip_result OR NOT EXISTS "${web_page_gzip}")
    message(FATAL_ERROR "Failed to generate ${web_page_gzip}: ${web_gzip_result} ${web_gzip_error}")
endif()

# The installed notes travel with this app image. CMake reconfigures when the
# changelog or generator changes, including when building from the IDE.
set(changelog "${CMAKE_CURRENT_LIST_DIR}/../CHANGELOG.md")
set(release_notes_generator "${CMAKE_CURRENT_LIST_DIR}/../tools/make_release_notes.py")
set(installed_notes "${CMAKE_CURRENT_BINARY_DIR}/installed_release_notes.json")
idf_build_get_property(firmware_version PROJECT_VER)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${changelog}" "${release_notes_generator}")
execute_process(
    COMMAND "${python}" "${release_notes_generator}" "${changelog}" "${firmware_version}" "${installed_notes}"
    RESULT_VARIABLE release_notes_result
    ERROR_VARIABLE release_notes_message
    ERROR_STRIP_TRAILING_WHITESPACE)
if(NOT release_notes_result STREQUAL "0")
    message(FATAL_ERROR "Failed to embed release notes: ${release_notes_message}")
elseif(release_notes_message)
    message(WARNING "${release_notes_message}")
endif()

idf_component_register(
    SRCS "app_main.cpp"
         "app/controller.cpp" "app/settings.cpp" "app/console_config.cpp"
         "display/screen.cpp"
         "display/tft_ui.cpp" "display/tft_fonts.cpp"
         "devices/sht41.cpp" "devices/rgb_light.cpp" "devices/sensor_calibration.cpp"
         "devices/i2c_bus.cpp" "devices/ds3231.cpp"
         "network/network.cpp" "network/wifi.cpp" "network/provisioning.cpp"
         "network/control.cpp" "network/clock.cpp" "network/ota.cpp" "network/dns_config.cpp"
         "audio/microphone.cpp" "audio/speaker.cpp"
         "voice/assistant.cpp" "voice/captions.cpp" "voice/http_transport.cpp" "voice/ws_transport.cpp"
         "voice/gateway_config.cpp" "voice/wake.cpp"
         "voice/commands.cpp" "voice/device_context.cpp"
         "diagnostics/resources.cpp" "diagnostics/device_logs.cpp"
         "diagnostics/logging.cpp"
    INCLUDE_DIRS "."
    REQUIRES esp_lcd esp_driver_spi esp_driver_gpio esp_driver_i2c esp_driver_rmt esp_driver_ledc bootloader_support
             esp_driver_i2s esp_wifi esp_netif esp_event nvs_flash
             esp_http_client cjson mbedtls lwip esp_timer esp_rom heap
             esp_app_format spi_flash esp_http_server esp_websocket_client
             app_update console
    EMBED_FILES "web/index.html.gz"
    EMBED_TXTFILES "${installed_notes}"
)

idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
idf_component_get_property(lvgl_dir lvgl__lvgl COMPONENT_DIR)
idf_component_get_property(freetype_lib espressif__freetype COMPONENT_LIB)
target_link_libraries(${lvgl_lib} PRIVATE ${freetype_lib})
target_sources(${lvgl_lib} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/display/lv_memory.c")
# LVGL supplies FT_Stream_Open and FT_New_Memory for its read-only lv_fs port.
set_property(SOURCE "${lvgl_dir}/src/libs/freetype/lv_ftsystem.c"
             TARGET_DIRECTORY ${lvgl_lib} APPEND PROPERTY COMPILE_DEFINITIONS FT2_BUILD_LIBRARY)
get_target_property(freetype_sources freetype SOURCES)
list(FILTER freetype_sources EXCLUDE REGEX "/ftsystem\\.c$")
set_property(TARGET freetype PROPERTY SOURCES "${freetype_sources}")
# Pull the platform object from liblvgl before libfreetype needs its symbols.
target_link_options(${COMPONENT_LIB} INTERFACE "LINKER:--undefined=FT_Stream_Open")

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
