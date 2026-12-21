# SPDX-License-Identifier: GPL-3.0-or-later
#
# JUCE 8.0.18's AUv2 ScopedPlayHead calls only the old transport callback,
# which has no recording field. The bundled AUBase already stores the full
# HostCallbackInfo. Extend only the AU wrapper in this build directory, leaving
# JUCE itself untouched. Never infer recording from playback on legacy hosts.
get_target_property(_modules juce::juce_audio_plugin_client INTERFACE_JUCE_MODULE_PATH)
set(_wrapper "${_modules}/juce_audio_plugin_client/juce_audio_plugin_client_AU_1.mm")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_wrapper}")
file(READ "${_wrapper}" _source)
set(_original "if (audioUnit.CallHostTransportState (")
set(_extension [=[
const auto& callbacks = audioUnit.GetHostCallbackInfo();
            Boolean recording = false;
            if (callbacks.transportStateProc2 != nullptr
                && callbacks.transportStateProc2 (callbacks.hostUserData, &playing, &recording,
                                                  &playchanged, &outCurrentSampleInTimeLine,
                                                  &looping, &outCycleStartBeat, &outCycleEndBeat) == noErr)
            {
                info.setIsPlaying (playing);
                info.setIsRecording (recording);
                info.setIsLooping (looping);
                info.setLoopPoints (LoopPoints { outCycleStartBeat, outCycleEndBeat });
                setTimeInSamples (outCurrentSampleInTimeLine);
            }
            else if (audioUnit.CallHostTransportState (]=])
string(REPLACE "${_original}" "${_extension}" _extended "${_source}")
if(_extended STREQUAL _source)
    message(WARNING "JUCE AU wrapper changed. Check host recording support before releasing.")
else()
    set(_generated "${CMAKE_CURRENT_BINARY_DIR}/ChoralimAUTransport.mm")
    file(GENERATE OUTPUT "${_generated}" CONTENT "${_extended}")
    set_source_files_properties("${_wrapper}" PROPERTIES HEADER_FILE_ONLY TRUE)
    target_sources(ChoralimPlugin_AU PRIVATE "${_generated}")
endif()
