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

if(APPLE AND CHORALIM_BUILD_APP)
    add_executable(choralim-review-tests test_openai_review.mm ReviewAdapter.mm)
    target_include_directories(choralim-review-tests PRIVATE ../app/src ../core/libchoralim-core/include)
    target_link_libraries(choralim-review-tests PRIVATE "-framework Foundation" "-framework AppKit")
    target_compile_options(choralim-review-tests PRIVATE -fobjc-arc -std=c++20 -UNDEBUG)
    add_test(NAME media.openai-review COMMAND choralim-review-tests)
    set_tests_properties(media.openai-review PROPERTIES TIMEOUT 20)
endif()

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
    test_guitar_isolation.cpp
    test_technique_detection.cpp
    test_fretboard_solver.cpp
    test_tab_document.cpp
    test_core_edges.cpp
    test_technique_edges.cpp
    test_calibration_limits.cpp
    test_profile_coverage.cpp
    test_fret_reliability.cpp
    test_masked_bend.cpp
    test_score_pdf.cpp
    test_score_limits.cpp
)

target_link_libraries(choralim-core-tests
    PRIVATE
        choralim::core
        Catch2::Catch2WithMain
        Threads::Threads
)

choralim_configure_test_target(choralim-core-tests)
if(CHORALIM_ENABLE_ONNX)
    option(CHORALIM_TEST_GUITAR_ISOLATION "Run the full guitar separator test (about 3 GiB RAM)" OFF)
    if(CHORALIM_TEST_GUITAR_ISOLATION)
        target_compile_definitions(choralim-core-tests PRIVATE
            CHORALIM_TEST_GUITAR_MODEL="${CMAKE_CURRENT_SOURCE_DIR}/../models/guitar.onnx")
    endif()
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

# =============================================================================
# choralim-routing-tests — deterministic split-clock drift & routing tests
# =============================================================================
if(CHORALIM_HAS_JUCE)
    juce_add_console_app(choralim-routing-tests PRODUCT_NAME "choralim-routing-tests")
    if(APPLE)
        target_sources(choralim-routing-tests PRIVATE test_coreaudio_routing.cpp)
    endif()
    target_sources(choralim-routing-tests
        PRIVATE
            rt_alloc_hook.cpp
            test_audio_routing.cpp
            ../app/src/SplitAudioIODevice.cpp
    )
    target_link_libraries(choralim-routing-tests
        PRIVATE
            choralim::core
            Catch2::Catch2WithMain
            Threads::Threads
            juce::juce_audio_devices
    )
    target_compile_definitions(choralim-routing-tests PRIVATE
        CHORALIM_ROUTING_TESTS_WITH_JUCE=1
        JUCE_USE_CURL=0
        JUCE_WEB_BROWSER=0)
else()
    add_executable(choralim-routing-tests
        rt_alloc_hook.cpp
        test_audio_routing.cpp
    )
    target_link_libraries(choralim-routing-tests
        PRIVATE
            choralim::core
            Catch2::Catch2WithMain
            Threads::Threads
    )
endif()

target_include_directories(choralim-routing-tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../app/src
)

choralim_configure_test_target(choralim-routing-tests)

catch_discover_tests(choralim-routing-tests
    TEST_PREFIX "routing."
    DISCOVERY_MODE PRE_TEST
)

find_package(Python3 3.10 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME companion.fl
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover -s "${PROJECT_SOURCE_DIR}/plugin/bridges/fl")
    add_test(NAME package.preview
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_package_preview.py")
    add_test(NAME bench.mic-stress
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/bench/mic_stress_test.py")
    add_test(NAME bench.metrics
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/bench/test_eval_golden_wav.py")
    add_test(NAME bench.monitor-latency
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/bench/test_monitor_latency.py")
    if(TARGET choralim-cli)
        set(_cli_test_options)
        if(CHORALIM_ENABLE_ONNX)
            list(APPEND _cli_test_options --models "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/onnx")
        endif()
        add_test(NAME bench.cli
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/bench/test_cli.py"
                    "$<TARGET_FILE:choralim-cli>" ${_cli_test_options})
        foreach(suite IN ITEMS lead_bends lead_cleanup)
            add_test(NAME bench.${suite}
                COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/bench/test_${suite}.py"
                        "$<TARGET_FILE:choralim-cli>")
        endforeach()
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
        test_studio_score.cpp
        ../app/src/TakeSession.cpp
        ../app/src/PracticePlayback.cpp
        ../app/src/TabPluginRender.cpp
        test_tab_guitar.cpp
        test_practice_speed.cpp
        test_take_session.cpp
        test_audio_import.cpp
        test_neck_motion.cpp
        test_hand_geometry.cpp
        test_take_transport.cpp
        rt_alloc_hook.cpp
        test_plugin_processor.cpp
        test_plugin_di_fixtures.cpp   # opt-in: CHORALIM_DI_FIXTURE_DIR, skipped when unset
    )

    if(APPLE AND CHORALIM_BUILD_APP)
        # Exercise the desktop and insert against deterministic device, file,
        # camera and WebView adapters. The test executable never links the
        # online review client. Camera and media sources are included by their
        # corresponding tests so that only OS boundaries need to be replaced.
        target_sources(choralim-plugin-tests PRIVATE
            test_studio_bridges.cpp test_studio_media.cpp test_audio_engine.cpp test_shell_edges.cpp test_video_analysis.mm
            ../app/src/AudioEngine.cpp
            test_camera_session.mm
            ../app/src/VideoAnalysis.mm ../app/src/LocalReview.cpp)
        set_source_files_properties(test_video_analysis.mm test_camera_session.mm ../app/src/VideoAnalysis.mm
            PROPERTIES COMPILE_OPTIONS "-fobjc-arc;-std=c++20")
        target_link_libraries(choralim-plugin-tests PRIVATE
            "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo"
            "-framework CoreImage" "-framework CoreGraphics" "-framework ImageIO" "-framework Foundation")
        if(CHORALIM_ENABLE_ONNX)
            target_sources(choralim-plugin-tests PRIVATE ../app/src/HandModel.cpp)
            target_link_libraries(choralim-plugin-tests PRIVATE choralim_onnxruntime)
            set_source_files_properties(test_video_analysis.mm ../app/src/VideoAnalysis.mm
                PROPERTIES COMPILE_DEFINITIONS CHORALIM_VIDEO_PROBE=1)
        endif()
    endif()

    # choralim/shell/ProfileStore.h (shared app/plugin profile store used by the state tests).
    target_include_directories(choralim-plugin-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../app/shared ${CMAKE_CURRENT_SOURCE_DIR}/../app/src)
    choralim_stage_onnx_runtime(choralim-plugin-tests)
    if(CHORALIM_BUILD_HOST)
        file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/MonitorPaths.h"
            CONTENT "constexpr auto workerPath = \"$<TARGET_FILE:choralim-plugin-host>\";\nconstexpr auto scannerPath = \"$<TARGET_FILE:choralim-scanner>\";\n")
        add_dependencies(choralim-plugin-tests choralim-scanner choralim-plugin-host)
        target_include_directories(choralim-plugin-tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>")
        include(HostFixture.cmake)
        if(APPLE)
            target_sources(choralim-plugin-tests PRIVATE test_scanner_edges.cpp test_worker_edges.cpp)
        endif()
        target_sources(choralim-plugin-tests PRIVATE test_monitor_worker.cpp test_tab_plugins.cpp ../app/src/MonitorHostClient.cpp)
        target_compile_definitions(choralim-plugin-tests PRIVATE CHORALIM_WITH_MONITOR=1)
        # MonitorHostClient finds the helper beside the test binary. Refresh it even when
        # only the worker changed, so its benchmark and the direct IPC tests use the same build.
        add_custom_target(choralim-stage-test-host
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:choralim-plugin-tests>"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:choralim-plugin-host>"
                "$<TARGET_FILE_DIR:choralim-plugin-tests>"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:choralim-scanner>"
                "$<TARGET_FILE_DIR:choralim-plugin-tests>"
            DEPENDS choralim-plugin-host choralim-scanner
            VERBATIM)
        add_dependencies(choralim-plugin-tests choralim-stage-test-host)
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

    # Generate a playable project and both PDF proofs with the production codecs.
    add_custom_target(choralim-score-example
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/score-samples"
        COMMAND ${CMAKE_COMMAND} -E env "CHORALIM_SCORE_EXAMPLE_DIR=${CMAKE_BINARY_DIR}/score-samples"
                "$<TARGET_FILE:choralim-plugin-tests>" "[studio-score]"
        DEPENDS choralim-plugin-tests
        VERBATIM)

    catch_discover_tests(choralim-plugin-tests
        TEST_PREFIX "plugin."
        DISCOVERY_MODE PRE_TEST
    )
endif()
