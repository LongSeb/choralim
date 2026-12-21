# SPDX-License-Identifier: GPL-3.0-or-later
#
# Choralim DAW insert plugin (shared-code target: ChoralimPlugin; format targets:
# ChoralimPlugin_VST3 and, on macOS, ChoralimPlugin_AU).
#
# Designed for Insert Slot 1 before an amp sim: reports 0 samples of latency, passes the DAW
# track through bit-identically, and captures one selected dry channel only with explicit consent.

# Shared JUCE shell code (calibration bridge, profile store, Tap A worker, WebUI resources) lives
# with the standalone app so both targets compile the same header-only implementation, even when
# CHORALIM_BUILD_APP=OFF.
include(${CMAKE_CURRENT_LIST_DIR}/../app/shared/ChoralimShellShared.cmake)

# cmake/Dependencies.cmake sets CHORALIM_HAS_WEBVIEW2 only once the WebView2 NuGet package is
# actually available; NEEDS_WEBVIEW2 runs find_package(WebView2 REQUIRED), so gate on that result.
set(_choralim_plugin_use_webview2 OFF)
if(WIN32)
    if(DEFINED CHORALIM_HAS_WEBVIEW2)
        if(CHORALIM_HAS_WEBVIEW2)
            set(_choralim_plugin_use_webview2 ON)
        endif()
    elseif(NOT DEFINED CHORALIM_ENABLE_WEBVIEW2 OR CHORALIM_ENABLE_WEBVIEW2)
        set(_choralim_plugin_use_webview2 ON)
    endif()
endif()

set(CHORALIM_EXTRA_PLUGIN_FORMATS "")
if(APPLE)
    list(APPEND CHORALIM_EXTRA_PLUGIN_FORMATS AU)
endif()

set(_choralim_plugin_extra_args "")
if(_choralim_plugin_use_webview2)
    list(APPEND _choralim_plugin_extra_args NEEDS_WEBVIEW2 TRUE)
endif()

juce_add_plugin(ChoralimPlugin
    PRODUCT_NAME "Choralim"
    COMPANY_NAME "Choralim"
    BUNDLE_ID "com.choralim.plugin"
    VERSION "${PROJECT_VERSION}"
    PLUGIN_MANUFACTURER_CODE Chrm
    PLUGIN_CODE Chrl
    FORMATS VST3 ${CHORALIM_EXTRA_PLUGIN_FORMATS}
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE
    COPY_PLUGIN_AFTER_BUILD FALSE
    VST3_AUTO_MANIFEST FALSE
    VST3_CATEGORIES Fx Analyzer
    AU_MAIN_TYPE kAudioUnitType_Effect
    NEEDS_WEB_BROWSER TRUE
    NEEDS_CURL FALSE
    ${_choralim_plugin_extra_args})

# The manifest helper loads the binary, so its runtime DLLs must already exist.
choralim_stage_onnx_runtime(ChoralimPlugin_VST3)
juce_enable_vst3_manifest_step(ChoralimPlugin)

if(APPLE)
    include(AUTransport.cmake)
endif()

juce_add_binary_data(ChoralimInsertUI
    HEADER_NAME "ChoralimInsertUI.h"
    NAMESPACE ChoralimInsertUI
    SOURCES insert.html insert.css insert.js)

target_sources(ChoralimPlugin
    PRIVATE
        src/PluginTake.h
        src/PluginTake.cpp
        src/PluginProcessor.h
        src/PluginProcessor.cpp
        src/PluginEditor.h
        src/PluginEditor.cpp
        ${CHORALIM_SHELL_SHARED_HEADERS})

# tests/test_plugin_processor.cpp includes "PluginProcessor.h" and links ChoralimPlugin directly.
target_include_directories(ChoralimPlugin PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src ${CHORALIM_SHELL_SHARED_DIR})

# JUCE links its modules into the shared-code target privately (their INTERFACE_SOURCES must be
# compiled exactly once) and already re-exports the module compile definitions. Consumers other
# than JUCE's own format wrappers (the Catch2 plugin tests) also need the module include paths, so
# re-export them the same way JUCE's _juce_link_plugin_wrapper() does for VST3/AU.
target_include_directories(ChoralimPlugin INTERFACE
    $<TARGET_PROPERTY:ChoralimPlugin,INCLUDE_DIRECTORIES>)

# PRIVATE is sufficient: juce_add_plugin re-exports the shared-code compile definitions to
# consumers (format wrappers and tests) through the target's INTERFACE_COMPILE_DEFINITIONS.
target_compile_definitions(ChoralimPlugin
    PRIVATE
        JUCE_WEB_BROWSER=1
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_STRICT_REFCOUNTEDPOINTER=1)

if(_choralim_plugin_use_webview2)
    target_compile_definitions(ChoralimPlugin PRIVATE JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1)
endif()

target_link_libraries(ChoralimPlugin
    PRIVATE
        ChoralimWebUI
        ChoralimInsertUI
        juce::juce_audio_basics
        juce::juce_audio_processors
        juce::juce_audio_utils
        juce::juce_gui_basics
        juce::juce_gui_extra
        juce::juce_recommended_warning_flags
    PUBLIC
        choralim::core
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags)

if(COMMAND choralim_apply_compiler_warnings)
    choralim_apply_compiler_warnings(ChoralimPlugin)
endif()

unset(_choralim_plugin_use_webview2)
unset(_choralim_plugin_extra_args)
