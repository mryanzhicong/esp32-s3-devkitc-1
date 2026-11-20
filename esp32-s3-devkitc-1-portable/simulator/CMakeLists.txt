cmake_minimum_required(VERSION 3.24)
project(portable_tft_simulator LANGUAGES C CXX)

include(FetchContent)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(SDL_SHARED OFF CACHE BOOL "")
set(SDL_STATIC ON CACHE BOOL "")
set(SDL_TEST OFF CACHE BOOL "")
set(FT_DISABLE_BZIP2 ON CACHE BOOL "")
set(FT_DISABLE_BROTLI ON CACHE BOOL "")
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "")
set(FT_DISABLE_PNG ON CACHE BOOL "")
set(FT_DISABLE_ZLIB ON CACHE BOOL "")
FetchContent_Declare(sdl
    URL https://codeload.github.com/libsdl-org/SDL/tar.gz/refs/tags/release-2.32.10
    URL_HASH SHA256=03f9d7c191a837525c9cda6406af2f2e48be02b5e7eb03d949cc9f1e9ca41c8b)
FetchContent_Declare(freetype
    URL https://codeload.github.com/freetype/freetype/tar.gz/refs/tags/VER-2-14-1
    URL_HASH SHA256=44bd69d1f0750603410cfd4f26f1c5523c5a3a087a2dfa8639b757dc7c6677be)
FetchContent_MakeAvailable(sdl freetype)

set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h" CACHE FILEPATH "")
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "")
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "")
set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "")
FetchContent_Declare(lvgl
    URL https://codeload.github.com/lvgl/lvgl/tar.gz/refs/tags/v9.4.0
    URL_HASH SHA256=932c864de98431b38c5758a87f1de12bbee7b76943b8312bcf13d2f29ac14627)
FetchContent_MakeAvailable(lvgl)
target_link_libraries(lvgl PRIVATE freetype)

add_executable(tft_sim main.cpp ../firmware/main/display/tft_ui.cpp)
target_include_directories(tft_sim PRIVATE ../firmware/main)
target_link_libraries(tft_sim PRIVATE lvgl::lvgl SDL2::SDL2-static)
target_compile_definitions(tft_sim PRIVATE SDL_MAIN_HANDLED)
target_compile_options(tft_sim PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
if(MINGW)
    target_link_options(tft_sim PRIVATE -static)
endif()
add_custom_command(TARGET tft_sim POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/../firmware/fonts/HarmonyOS_Sans_SC_Medium.ttf"
        "${CMAKE_CURRENT_SOURCE_DIR}/../firmware/fonts/HarmonyOS_Sans_LICENSE.txt"
        "$<TARGET_FILE_DIR:tft_sim>"
    VERBATIM)
