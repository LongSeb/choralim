# SPDX-License-Identifier: GPL-3.0-or-later
#
# Choralim Studio — standalone JUCE 8 desktop shell (target: Choralim).
#
# Owns the hardware audio device (CoreAudio / WASAPI Exclusive / opt-in ASIO), feeds the
# Dry DI input into choralim::core::DualPathRouter on the RT callback, drains Tap A on a
# background consumer thread, and hosts the ChoralimWebUI bundle inside a JUCE 8
# WebBrowserComponent (WKWebView on macOS, statically linked Edge WebView2 on Windows).

# ---- Shared JUCE shell code (also compiled into plugin/) ------------------------------------
# Header-only GPLv3 code shared by the standalone app and the DAW plugin: the calibration native
# bridge, *.choralim-profile.json store, Tap A calibration worker and WebUI resource provider.
include(${CMAKE_CURRENT_LIST_DIR}/shared/ChoralimShellShared.cmake)

# ---- WebView backend selection --------------------------------------------------------------
# cmake/Dependencies.cmake sets CHORALIM_HAS_WEBVIEW2 only once the WebView2 NuGet package is
# actually available; NEEDS_WEBVIEW2 runs find_package(WebView2 REQUIRED), so gate on that result.
set(_choralim_app_use_webview2 OFF)
if(WIN32)
    if(DEFINED CHORALIM_HAS_WEBVIEW2)
        if(CHORALIM_HAS_WEBVIEW2)
            set(_choralim_app_use_webview2 ON)
        endif()
    elseif(NOT DEFINED CHORALIM_ENABLE_WEBVIEW2 OR CHORALIM_ENABLE_WEBVIEW2)
        set(_choralim_app_use_webview2 ON)
    endif()
endif()

set(_choralim_app_extra_args "")
if(_choralim_app_use_webview2)
    # NEEDS_WEBVIEW2 makes JUCE run find_package(WebView2) and link juce::juce_webview2.
    list(APPEND _choralim_app_extra_args NEEDS_WEBVIEW2 TRUE)
endif()

juce_add_gui_app(Choralim
    PRODUCT_NAME "Choralim"
    COMPANY_NAME "Choralim"
    BUNDLE_ID "com.choralim.studio"
    ICON_BIG "${CMAKE_CURRENT_SOURCE_DIR}/assets/choralim.png"
    ICON_SMALL "${CMAKE_CURRENT_SOURCE_DIR}/assets/choralim-small.png"
    VERSION "${PROJECT_VERSION}"
    CAMERA_PERMISSION_ENABLED TRUE
    CAMERA_PERMISSION_TEXT "Enable video for this take to review your playing and estimate fretting-hand position on this Mac."
    MICROPHONE_PERMISSION_ENABLED TRUE
    MICROPHONE_PERMISSION_TEXT "Choralim needs audio input access to capture the dry DI signal from your guitar for calibration and transcription."
    NEEDS_WEB_BROWSER TRUE
    NEEDS_CURL FALSE
    ${_choralim_app_extra_args})

target_sources(Choralim
    PRIVATE
        src/Main.cpp
        src/AsyncAudioBridge.h
        src/AudioEngine.h
        src/AudioEngine.cpp
        src/AudioRoutingPolicy.h
        src/CoreAudioRouting.h
        src/CoreAudioRouting.cpp
        src/SplitAudioIODevice.h
        src/SplitAudioIODevice.cpp
        src/PluginPicker.h
        src/TakeTransport.h
        src/TakeProject.cpp
        src/TakeProject.h
        src/TakeSession.h
        src/TakeSession.cpp
        src/PracticePlayback.cpp
        src/TabPluginRender.cpp
        src/AudioImport.h
        src/StudioMedia.h
        src/StudioMedia.cpp
        src/MainComponent.h
        src/MainComponent.cpp
        ${CHORALIM_SHELL_SHARED_HEADERS})

target_include_directories(Choralim PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CHORALIM_SHELL_SHARED_DIR})
if(CHORALIM_BUILD_HOST)
    target_sources(Choralim PRIVATE src/MonitorHostClient.h src/MonitorHostClient.cpp)
endif()
if(APPLE)
    option(CHORALIM_ENABLE_OPENAI_REVIEW "Include optional online review of movie frames on macOS" ON)
    target_sources(Choralim PRIVATE src/StudioCamera.mm src/VideoAnalysis.mm)
    if(CHORALIM_ENABLE_OPENAI_REVIEW)
        target_sources(Choralim PRIVATE src/OpenAIHandReview.mm)
    else()
        target_sources(Choralim PRIVATE src/LocalReview.cpp)
    endif()
    set_source_files_properties(src/StudioCamera.mm src/VideoAnalysis.mm src/OpenAIHandReview.mm PROPERTIES
        COMPILE_OPTIONS "-fobjc-arc;-std=c++20")
    target_link_libraries(Choralim PRIVATE "-framework AVFoundation" "-framework CoreMedia"
        "-framework CoreVideo" "-framework CoreImage" "-framework CoreGraphics" "-framework ImageIO"
        "-framework Foundation")
    if(CHORALIM_ENABLE_ONNX)
        target_link_libraries(Choralim PRIVATE choralim_onnxruntime)
        set(_hands "${CMAKE_CURRENT_SOURCE_DIR}/../models/hands")
        set(_hand_assets
            "${_hands}/palm_detection_mediapipe_2023feb.onnx"
            "${_hands}/handpose_estimation_mediapipe_2023feb.onnx"
            "${_hands}/LICENSE" "${_hands}/README.md")
        target_sources(Choralim PRIVATE src/HandModel.cpp ${_hand_assets})
        set_source_files_properties(${_hand_assets} PROPERTIES MACOSX_PACKAGE_LOCATION Resources/hands)
    endif()
elseif(WIN32)
    target_sources(Choralim PRIVATE src/VideoAnalysisWin.cpp)
    target_link_libraries(Choralim PRIVATE mfuuid ole32)
endif()
choralim_stage_onnx_runtime(Choralim)
if(CHORALIM_ENABLE_ONNX)
    set(_studio_models
        "${CMAKE_CURRENT_SOURCE_DIR}/../models/standard.onnx"
        "${CMAKE_CURRENT_SOURCE_DIR}/../models/guitar.onnx"
        "${CMAKE_CURRENT_SOURCE_DIR}/../models/DEMUCS-LICENSE.txt")
    if(APPLE)
        target_sources(Choralim PRIVATE ${_studio_models})
        set_source_files_properties(${_studio_models} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    else()
        set_property(TARGET Choralim APPEND PROPERTY LINK_DEPENDS ${_studio_models})
        add_custom_command(TARGET Choralim POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                ${_studio_models} "$<TARGET_FILE_DIR:Choralim>"
            VERBATIM)
    endif()
endif()

target_compile_definitions(Choralim
    PRIVATE
        CHORALIM_WITH_MONITOR=$<BOOL:${CHORALIM_BUILD_HOST}>
        JUCE_WEB_BROWSER=1
        JUCE_USE_CURL=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_STRICT_REFCOUNTEDPOINTER=1
        JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:Choralim,JUCE_PRODUCT_NAME>"
        JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:Choralim,JUCE_VERSION>")

if(_choralim_app_use_webview2)
    target_compile_definitions(Choralim PRIVATE JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1)
endif()

target_link_libraries(Choralim
    PRIVATE
        ChoralimWebUI
        choralim::core
        juce::juce_audio_basics
        juce::juce_audio_devices
        juce::juce_audio_utils
        juce::juce_gui_basics
        juce::juce_gui_extra
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)

if(COMMAND choralim_apply_compiler_warnings)
    choralim_apply_compiler_warnings(Choralim)
endif()

if(COMMAND choralim_configure_asio)
    choralim_configure_asio(Choralim)
endif()

unset(_choralim_app_use_webview2)
unset(_choralim_app_extra_args)
