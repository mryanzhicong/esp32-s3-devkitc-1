# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.22)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# Firmware version: shown on the screen, in the management page and in the manifest.
# It must be 1-31 characters of letters, digits, dot, underscore or dash.
# Without the set() below the version falls back to git describe, then to build time.
set(PROJECT_VER "1.2.1")
if(NOT DEFINED PROJECT_VER)
    execute_process(
        COMMAND git describe --tags --always --dirty
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_VARIABLE git_version
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE git_result)
    if(git_result OR NOT git_version)
        string(TIMESTAMP git_version "%Y%m%d-%H%M")
    endif()
    # Release tooling and the manifest accept letters, digits, dot, underscore and
    # dash only; keep the version inside those characters before truncating.
    string(REGEX REPLACE "[^A-Za-z0-9._-]" "-" git_version "${git_version}")
    string(SUBSTRING "${git_version}" 0 31 PROJECT_VER)
endif()

project(DevKitC-Portable)
