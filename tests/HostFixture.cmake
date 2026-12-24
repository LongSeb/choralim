# SPDX-License-Identifier: GPL-3.0-or-later
# Keep this effect inside the test build. It must never be copied to a system
# plug-in directory or packaged alongside Choralim.
if(NOT TARGET choralim-plugin-tests OR NOT TARGET choralim-plugin-host OR NOT (APPLE OR WIN32))
    return()
endif()

juce_add_plugin(ChoralimTestGain
    COMPANY_NAME "Choralim Tests"
    BUNDLE_ID "com.choralim.tests.halfgain"
    PLUGIN_MANUFACTURER_CODE ChTs
    PLUGIN_CODE HgTs
    PRODUCT_NAME "Half Gain"
    FORMATS VST3
    VST3_AUTO_MANIFEST FALSE
    COPY_PLUGIN_AFTER_BUILD FALSE)
target_sources(ChoralimTestGain PRIVATE "${CMAKE_CURRENT_LIST_DIR}/fixtures/host/HalfGain.cpp")
target_compile_definitions(ChoralimTestGain PRIVATE
    JUCE_VST3_CAN_REPLACE_VST2=0 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(ChoralimTestGain PRIVATE juce::juce_audio_processors)

# JUCE supplies the actual bundle path, including the selected build configuration.
get_target_property(_half_gain ChoralimTestGain_VST3 JUCE_PLUGIN_ARTEFACT_FILE)
set_property(SOURCE test_monitor_worker.cpp test_tab_plugins.cpp test_studio_bridges.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS CHORALIM_BUILTIN_GAIN_VST3="${_half_gain}")
add_dependencies(choralim-plugin-tests ChoralimTestGain_VST3)
if(TARGET ChoralimPlugin_VST3)
    get_target_property(_selfVst ChoralimPlugin_VST3 JUCE_PLUGIN_ARTEFACT_FILE)
    set_property(SOURCE test_monitor_worker.cpp APPEND PROPERTY
        COMPILE_DEFINITIONS CHORALIM_SELF_VST3="${_selfVst}")
    add_dependencies(choralim-plugin-tests ChoralimPlugin_VST3)
endif()

# An instrument with no oscillator. Two impulses expose host timing, the
# effective rate, and latency compensation without playing audio on a device.
juce_add_plugin(ChoralimTestEvents
    COMPANY_NAME "Choralim Tests"
    BUNDLE_ID "com.choralim.tests.events"
    PLUGIN_MANUFACTURER_CODE ChTs
    PLUGIN_CODE EvTs
    PRODUCT_NAME "Choralim Event Probe"
    IS_SYNTH TRUE
    NEEDS_MIDI_INPUT TRUE
    FORMATS VST3
    VST3_AUTO_MANIFEST FALSE
    COPY_PLUGIN_AFTER_BUILD FALSE)
target_sources(ChoralimTestEvents PRIVATE "${CMAKE_CURRENT_LIST_DIR}/fixtures/host/EventProbe.cpp")
target_compile_definitions(ChoralimTestEvents PRIVATE
    JUCE_VST3_CAN_REPLACE_VST2=0 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(ChoralimTestEvents PRIVATE juce::juce_audio_processors)
get_target_property(_events ChoralimTestEvents_VST3 JUCE_PLUGIN_ARTEFACT_FILE)
set_property(SOURCE test_tab_plugins.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS CHORALIM_BUILTIN_EVENT_VST3="${_events}")
add_dependencies(choralim-plugin-tests ChoralimTestEvents_VST3)
