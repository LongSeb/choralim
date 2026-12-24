# SPDX-License-Identifier: Apache-2.0
#
# libchoralim-core — pure, portable C++20 DSP / calibration / real-time core.
#
# Hard rules for this target:
#   * ZERO JUCE headers, ZERO OS UI headers.
#   * Builds standalone (`cmake -S core/libchoralim-core -B build`) or as a
#     subdirectory of the root Choralim project.
#   * Real-time entry points perform no heap allocation, locking, I/O or
#     exception throwing (verified with RTSan in CI).

cmake_minimum_required(VERSION 3.22)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(choralim-core
        VERSION 0.3.0
        DESCRIPTION "Choralim pure C++20 DSP and real-time core"
        LANGUAGES CXX)
endif()

add_library(choralim-core STATIC
    src/rt_safety.cpp
    src/dual_path_router.cpp
    src/tuning.cpp
    src/fft.cpp
    src/pitch_tracker.cpp
    src/guitar_profile.cpp
    src/calibration_analyzer.cpp
    src/calibration_session.cpp
    src/transcription.cpp
    src/lead_line.cpp
    src/guitar_isolation.cpp
    src/transcription_dsp.cpp
    src/transcription_model.cpp
    src/technique_detection.cpp
    src/fretboard_solver.cpp
    src/tab_document.cpp
    src/score_pdf.cpp
    src/midi_export.cpp
)
add_library(choralim::core ALIAS choralim-core)

include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/OnnxRuntime.cmake")
choralim_configure_onnx(choralim-core)

target_include_directories(choralim-core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_features(choralim-core PUBLIC cxx_std_20)

set_target_properties(choralim-core PROPERTIES
    OUTPUT_NAME choralim-core
    CXX_EXTENSIONS OFF
    # Linked into VST3/AU/CLAP shared-library plugins.
    POSITION_INDEPENDENT_CODE ON
)

if(MSVC)
    # Report the real language level and use standards-conforming parsing.
    target_compile_options(choralim-core PUBLIC /Zc:__cplusplus /permissive-)
endif()

# Project-wide policies are provided by the root CMake tree. When building the
# core on its own we fall back to an equivalent strict warning set.
if(COMMAND choralim_apply_compiler_warnings)
    choralim_apply_compiler_warnings(choralim-core)
elseif(MSVC)
    target_compile_options(choralim-core PRIVATE /W4)
else()
    target_compile_options(choralim-core PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(COMMAND choralim_apply_rt_sanitizer)
    choralim_apply_rt_sanitizer(choralim-core)
endif()
