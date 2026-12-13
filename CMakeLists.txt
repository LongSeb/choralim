# SPDX-License-Identifier: Apache-2.0
# ==============================================================================
# Choralim — Root CMake Build
#
#   core/libchoralim-core  Apache-2.0  Pure C++20 DSP / calibration / Viterbi /
#                                      Tab AST (zero JUCE headers, always built)
#   app/, plugin/, host/   GPLv3       JUCE 8 standalone, DAW plugin, and
#                                      out-of-process plugin scanner / host
#   ui/                    Apache-2.0  WebView frontend (ChoralimWebUI target)
#   tests/                 Apache-2.0  Catch2 v3 unit + golden-WAV tests
#
# Quick start:
#   cmake --preset core-only-tests && cmake --build --preset core-only-tests
#   ctest --preset core-only-tests
# ==============================================================================

cmake_minimum_required(VERSION 3.22)

# Must be set before project() so the first try-compile honours it.
if(APPLE AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "Minimum macOS deployment version")
endif()

project(Choralim
    VERSION 0.2.0
    DESCRIPTION "Guitar transcription and tablature studio"
    HOMEPAGE_URL "https://github.com/LongSeb/choralim"
    LANGUAGES C CXX)

# ------------------------------------------------------------------------------
# Language standard & global build settings
# ------------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Default to Release for single-config generators when nothing was specified.
get_property(CHORALIM_IS_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(NOT CHORALIM_IS_MULTI_CONFIG AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Debug Release RelWithDebInfo MinSizeRel)
endif()

set_property(GLOBAL PROPERTY USE_FOLDERS ON)

# ------------------------------------------------------------------------------
# Options
# ------------------------------------------------------------------------------
option(CHORALIM_BUILD_TESTS  "Build Catch2 unit tests and register them with CTest" ON)
option(CHORALIM_BUILD_APP    "Build the JUCE 8 standalone desktop application"      ON)
option(CHORALIM_BUILD_PLUGIN "Build the JUCE 8 VST3 / AU / CLAP DAW plugin"         ON)
option(CHORALIM_BUILD_HOST   "Build out-of-process plugin scanner / monitor host"   ON)

option(CHORALIM_ENABLE_ASIO  "Enable Steinberg ASIO on Windows (requires local ASIO SDK)" OFF)
set(CHORALIM_ASIO_SDK_DIR "" CACHE PATH "Path to the Steinberg ASIO SDK root (contains common/iasiodrv.h)")

option(CHORALIM_ENABLE_RTSAN "Instrument Choralim targets with Clang RealtimeSanitizer (-fsanitize=realtime)" OFF)

if(WIN32)
    set(_choralim_webview2_default ON)
else()
    set(_choralim_webview2_default OFF)
endif()
option(CHORALIM_ENABLE_WEBVIEW2
    "Fetch the Microsoft.Web.WebView2 NuGet package and link WebView2 statically (Windows only)"
    ${_choralim_webview2_default})
unset(_choralim_webview2_default)

# ------------------------------------------------------------------------------
# Helper modules (order matters: Dependencies reads the options above)
# ------------------------------------------------------------------------------
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

include(cmake/CompilerWarnings.cmake)
include(cmake/AsioConfig.cmake)
include(cmake/Dependencies.cmake)

# ------------------------------------------------------------------------------
# Subprojects
# ------------------------------------------------------------------------------
add_subdirectory(core/libchoralim-core)

if(CHORALIM_BUILD_APP OR CHORALIM_BUILD_PLUGIN)
    add_subdirectory(ui)        # provides ChoralimWebUI

    # Keep WAV decoding and resampling out of the portable DSP library.
    juce_add_console_app(choralim-cli PRODUCT_NAME "choralim-cli")
    target_sources(choralim-cli PRIVATE app/cli/main.cpp)
    set_target_properties(choralim-cli PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    target_link_libraries(choralim-cli PRIVATE choralim::core juce::juce_audio_formats)
    target_compile_definitions(choralim-cli PRIVATE
        JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0 JUCE_USE_FLAC=0 JUCE_USE_OGGVORBIS=0)
    choralim_apply_rt_sanitizer(choralim-cli)
    choralim_stage_onnx_runtime(choralim-cli)
endif()

if(CHORALIM_BUILD_APP)
    add_subdirectory(app)
endif()

if(CHORALIM_BUILD_PLUGIN)
    add_subdirectory(plugin)
endif()

if(CHORALIM_BUILD_HOST)
    add_subdirectory(host)
    if(TARGET Choralim)
        target_link_libraries(Choralim PRIVATE choralim::host_ipc)
        # Refresh the two isolated helpers even if only the worker changed
        # and the studio itself has no reason to relink.
        add_custom_target(choralim-stage-host
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:Choralim>"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:choralim-scanner>" "$<TARGET_FILE:choralim-plugin-host>"
                "$<TARGET_FILE_DIR:Choralim>"
            DEPENDS choralim-scanner choralim-plugin-host
            VERBATIM)
        add_dependencies(Choralim choralim-stage-host)
    endif()
endif()

if(CHORALIM_BUILD_TESTS)
    include(CTest)
    enable_testing()
    add_subdirectory(tests)
endif()

# ------------------------------------------------------------------------------
# Configuration summary
# ------------------------------------------------------------------------------
message(STATUS "")
message(STATUS "Choralim ${PROJECT_VERSION} configuration")
message(STATUS "  Build type ............ ${CMAKE_BUILD_TYPE}")
message(STATUS "  C++ compiler .......... ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
message(STATUS "  Tests ................. ${CHORALIM_BUILD_TESTS}")
message(STATUS "  Standalone app ........ ${CHORALIM_BUILD_APP}")
message(STATUS "  DAW plugin ............ ${CHORALIM_BUILD_PLUGIN}")
message(STATUS "  Plugin host/scanner ... ${CHORALIM_BUILD_HOST}")
message(STATUS "  ASIO .................. ${CHORALIM_ENABLE_ASIO}")
message(STATUS "  RTSan ................. ${CHORALIM_ENABLE_RTSAN}")
message(STATUS "  ONNX Runtime .......... ${CHORALIM_ENABLE_ONNX}")
if(WIN32)
    message(STATUS "  WebView2 (static) ..... ${CHORALIM_HAS_WEBVIEW2}")
endif()
if(APPLE)
    message(STATUS "  macOS target .......... ${CMAKE_OSX_DEPLOYMENT_TARGET} [${CMAKE_OSX_ARCHITECTURES}]")
endif()
message(STATUS "")
