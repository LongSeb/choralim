# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Sebi Torres and the Choralim Contributors.
#
# Choralim — Catch2 v3, real-time safety and offline transcription tests.
#
#   choralim-core-tests    Pure C++20 tests for libchoralim-core. ZERO JUCE dependency.
#   choralim-plugin-tests  JUCE 8 plugin smoke + DAW state recall tests (only when CHORALIM_BUILD_PLUGIN=ON),
#                          plus opt-in external dry-DI WAV fixtures (CHORALIM_DI_FIXTURE_DIR).
#
# Both executables link rt_alloc_hook.cpp, which replaces the global operator new
# family and reports every heap allocation to choralim::core so RTAllocGuard
# scopes can prove processBlock() is allocation-free.
#
# Expectations on the parent project:
#   * enable_testing() (or include(CTest)) is called at the root before add_subdirectory(tests).
#   * Catch2 v3 is available (FetchContent `Catch2` or find_package(Catch2 3)).
#   * add_subdirectory(plugin) happens before add_subdirectory(tests) when CHORALIM_BUILD_PLUGIN=ON.

# --- Catch2 CMake integration (catch_discover_tests) -------------------------
# include(Catch) lives in Catch2's `extras/` directory, which is not on the module
# path by default when Catch2 comes from FetchContent.
if(DEFINED catch2_SOURCE_DIR AND EXISTS "${catch2_SOURCE_DIR}/extras/Catch.cmake")
    list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")
elseif(DEFINED Catch2_DIR AND EXISTS "${Catch2_DIR}/Catch.cmake")
    list(APPEND CMAKE_MODULE_PATH "${Catch2_DIR}")
endif()
include(Catch)

find_package(Threads REQUIRED)

# Applies the project-wide warning / sanitizer helpers when the root defines them.
function(choralim_configure_test_target target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    set_target_properties(${target} PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF)
    if(COMMAND choralim_apply_compiler_warnings)
        choralim_apply_compiler_warnings(${target})
    endif()
    if(COMMAND choralim_apply_rt_sanitizer)
        choralim_apply_rt_sanitizer(${target})
    endif()
endfunction()

# =============================================================================
# choralim-core-tests — libchoralim-core only (no JUCE headers, no JUCE link)
# =============================================================================
add_executable(choralim-core-tests
    rt_alloc_hook.cpp
    test_spsc_ring_buffer.cpp
    test_dual_path_router.cpp
    test_tuning.cpp
    test_calibration_engine.cpp
    test_transcription.cpp
    test_transcription_dsp.cpp
    test_transcription_model.cpp
    test_fretboard_solver.cpp
    test_tab_document.cpp
    test_score_pdf.cpp
)

target_link_libraries(choralim-core-tests
    PRIVATE
        choralim::core
        Catch2::Catch2WithMain
        Threads::Threads
)

choralim_configure_test_target(choralim-core-tests)
if(CHORALIM_ENABLE_ONNX)
    target_compile_definitions(choralim-core-tests PRIVATE
        CHORALIM_STANDARD_MODEL="${CMAKE_CURRENT_SOURCE_DIR}/../models/standard.onnx"
        CHORALIM_ONNX_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/onnx")
endif()
choralim_stage_onnx_runtime(choralim-core-tests)

# PRE_TEST discovery: listing happens at ctest time, so a build never fails just
# because a freshly linked test binary cannot run on the build host.
catch_discover_tests(choralim-core-tests
    TEST_PREFIX "core."
    DISCOVERY_MODE PRE_TEST
)

find_package(Python3 3.10 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME bench.mic-stress
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/bench/mic_stress_test.py")
    add_test(NAME bench.metrics
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/bench/test_eval_golden_wav.py")
    if(TARGET choralim-cli)
        set(_cli_test_options)
        if(CHORALIM_ENABLE_ONNX)
            list(APPEND _cli_test_options --models "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/onnx")
        endif()
        add_test(NAME bench.cli
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/bench/test_cli.py"
                    "$<TARGET_FILE:choralim-cli>" ${_cli_test_options})
    endif()
else()
    message(STATUS "Python 3.10+ unavailable, skipping offline benchmark tests")
endif()

# =============================================================================
# choralim-plugin-tests — JUCE 8 ChoralimPlugin shared-code smoke tests
# =============================================================================
if(CHORALIM_BUILD_PLUGIN)
    if(NOT TARGET ChoralimPlugin)
        message(FATAL_ERROR
            "choralim-plugin-tests requires the ChoralimPlugin target. "
            "Call add_subdirectory(plugin) before add_subdirectory(tests).")
    endif()

    add_executable(choralim-plugin-tests
        ../app/src/TakeProject.cpp
        test_take_project.cpp
        ../app/src/TakeSession.cpp
        test_take_session.cpp
        test_take_transport.cpp
        rt_alloc_hook.cpp
        test_plugin_processor.cpp
        test_plugin_di_fixtures.cpp   # opt-in: CHORALIM_DI_FIXTURE_DIR, skipped when unset
    )

    # choralim/shell/ProfileStore.h (shared app/plugin profile store used by the state tests).
    target_include_directories(choralim-plugin-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../app/shared ${CMAKE_CURRENT_SOURCE_DIR}/../app/src)
    choralim_stage_onnx_runtime(choralim-plugin-tests)
    if(CHORALIM_BUILD_HOST)
        file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/MonitorPaths.h"
            CONTENT "constexpr auto workerPath = \"$<TARGET_FILE:choralim-plugin-host>\";\nconstexpr auto scannerPath = \"$<TARGET_FILE:choralim-scanner>\";\n")
        add_dependencies(choralim-plugin-tests choralim-scanner choralim-plugin-host)
        target_include_directories(choralim-plugin-tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>")
        target_sources(choralim-plugin-tests PRIVATE test_monitor_worker.cpp ../app/src/MonitorHostClient.cpp)
        target_compile_definitions(choralim-plugin-tests PRIVATE CHORALIM_WITH_MONITOR=1)
        add_custom_command(TARGET choralim-plugin-tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:choralim-plugin-host>"
                "$<TARGET_FILE_DIR:choralim-plugin-tests>" VERBATIM)
        target_link_libraries(choralim-plugin-tests PRIVATE choralim::host_ipc)
    endif()

    # ChoralimPlugin is the juce_add_plugin() shared-code static library. JUCE
    # module targets are normally linked PRIVATE to it (linking them again would
    # recompile JUCE's INTERFACE_SOURCES and duplicate every symbol), so their
    # compile-time usage requirements are not propagated. Pull in the evaluated,
    # transitive include directories and definitions (JuceHeader dir, module
    # paths, JucePlugin_* / JUCE_MODULE_AVAILABLE_* macros) without the sources.
    target_link_libraries(choralim-plugin-tests
        PRIVATE
            ChoralimPlugin
            choralim::core
            Catch2::Catch2WithMain
            Threads::Threads
    )

    target_compile_definitions(choralim-plugin-tests
        PRIVATE
            "$<TARGET_PROPERTY:ChoralimPlugin,COMPILE_DEFINITIONS>"
    )

    choralim_configure_test_target(choralim-plugin-tests)

    catch_discover_tests(choralim-plugin-tests
        TEST_PREFIX "plugin."
        DISCOVERY_MODE PRE_TEST
    )
endif()
