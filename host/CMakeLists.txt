# SPDX-License-Identifier: GPL-3.0-or-later
#
# Out-of-process plugin sandbox helpers.
#
#   choralim-scanner      VST3 discovery / validation in a throwaway process (--scan <path>), so a
#                         plugin that crashes while being scanned never takes the studio down.
#   choralim-plugin-host  Crash-isolated Tap B live monitor worker: hosts one VST3 effect, exchanges
#                         audio with Choralim Studio over shared memory, shows the plugin editor.
#
# With JUCE available (CHORALIM_BUILD_APP or CHORALIM_BUILD_PLUGIN) both helpers are JUCE 8
# console apps with VST3 hosting enabled. Core-only configurations (no JUCE fetched) keep building
# them as pure C++20 stubs that answer --version and --protocol only.
#
# Shared, JUCE-free IPC headers for the app side live in host/include (target choralim::host_ipc).

add_library(choralim_host_ipc INTERFACE)
add_library(choralim::host_ipc ALIAS choralim_host_ipc)
target_include_directories(choralim_host_ipc INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(choralim_host_ipc INTERFACE cxx_std_20)

function(_choralim_finish_host_tool target)
    target_link_libraries(${target} PRIVATE choralim::core choralim::host_ipc)
    target_compile_features(${target} PRIVATE cxx_std_20)
    set_target_properties(${target} PROPERTIES
        CXX_EXTENSIONS OFF
        FOLDER "host")

    if(COMMAND choralim_apply_compiler_warnings)
        choralim_apply_compiler_warnings(${target})
    endif()

    if(COMMAND choralim_apply_rt_sanitizer)
        choralim_apply_rt_sanitizer(${target})
    endif()
endfunction()

if(CHORALIM_HAS_JUCE AND COMMAND juce_add_console_app)
    # ---- JUCE 8 VST3 hosting helpers ------------------------------------------------------------
    function(_choralim_add_juce_host_tool target source)
        juce_add_console_app(${target}
            PRODUCT_NAME "${target}"
            COMPANY_NAME "Choralim"
            VERSION "${PROJECT_VERSION}")
        target_sources(${target} PRIVATE ${source})

        target_compile_definitions(${target}
            PRIVATE
                CHORALIM_HOST_WITH_JUCE=1
                JUCE_PLUGINHOST_VST3=1
                JUCE_PLUGINHOST_AU=0
                JUCE_PLUGINHOST_LADSPA=0
                JUCE_PLUGINHOST_LV2=0
                JUCE_PLUGINHOST_VST=0
                JUCE_USE_CURL=0
                JUCE_WEB_BROWSER=0
                JUCE_DISPLAY_SPLASH_SCREEN=0
                JUCE_STRICT_REFCOUNTEDPOINTER=1
                JUCE_APPLICATION_NAME_STRING="${target}"
                JUCE_APPLICATION_VERSION_STRING="${PROJECT_VERSION}")

        target_link_libraries(${target}
            PRIVATE
                juce::juce_audio_basics
                juce::juce_audio_processors
                juce::juce_gui_basics
                juce::juce_events
                juce::juce_core
            PUBLIC
                juce::juce_recommended_config_flags
                juce::juce_recommended_warning_flags)

        _choralim_finish_host_tool(${target})
    endfunction()

    _choralim_add_juce_host_tool(choralim-scanner scanner/main.cpp)
    _choralim_add_juce_host_tool(choralim-plugin-host worker/main.cpp)
    target_sources(choralim-plugin-host PRIVATE worker/TabRender.cpp worker/TabRenderIpc.h)
    if(APPLE)
        target_sources(choralim-plugin-host PRIVATE worker/MacApplication.mm)
    endif()

    # Expose staged helper locations for app/ packaging (artefact paths are generator-specific).
    set(CHORALIM_HOST_TOOLS choralim-scanner choralim-plugin-host CACHE INTERNAL "Choralim helper targets")
else()
    # ---- Core-only fallback: pure C++20 stubs (no JUCE) -----------------------------------------
    function(_choralim_add_stub_host_tool target source)
        add_executable(${target} ${source})
        _choralim_finish_host_tool(${target})
    endfunction()

    _choralim_add_stub_host_tool(choralim-scanner scanner/main.cpp)
    _choralim_add_stub_host_tool(choralim-plugin-host worker/main.cpp)
endif()
