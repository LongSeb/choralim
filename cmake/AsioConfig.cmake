# SPDX-License-Identifier: Apache-2.0
# ==============================================================================
# Choralim — ASIO / WASAPI device backend configuration
#
#   choralim_configure_asio(<target> [PRIVATE|PUBLIC|INTERFACE])
#
# Apply to the target that compiles the juce_audio_devices module (the
# juce_add_gui_app / juce_add_plugin shared-code target, or a static JUCE
# module library). Scope defaults to PRIVATE (INTERFACE for interface libs).
#
#   WIN32 AND CHORALIM_ENABLE_ASIO   -> JUCE_ASIO=1, JUCE_WASAPI=1,
#                                       include ${CHORALIM_ASIO_SDK_DIR}/common
#   otherwise                        -> JUCE_ASIO=0, JUCE_WASAPI=1
#                                       (JUCE_WASAPI is a no-op off Windows;
#                                        CoreAudio is always on for macOS)
#
# The Steinberg ASIO SDK is never vendored or downloaded: its licence forbids
# redistribution, so each developer points CHORALIM_ASIO_SDK_DIR at a local copy.
# ==============================================================================

include_guard(GLOBAL)

set(CHORALIM_ASIO_ACTIVE OFF)

if(CHORALIM_ENABLE_ASIO)
    if(NOT WIN32)
        message(WARNING "CHORALIM_ENABLE_ASIO=ON is ignored on non-Windows platforms.")
    else()
        if(CHORALIM_ASIO_SDK_DIR STREQUAL "")
            message(FATAL_ERROR
                "CHORALIM_ENABLE_ASIO=ON but CHORALIM_ASIO_SDK_DIR is empty.\n"
                "Download the ASIO SDK from https://www.steinberg.net/developers/ and configure with\n"
                "  -DCHORALIM_ASIO_SDK_DIR=C:/path/to/asiosdk")
        endif()
        file(TO_CMAKE_PATH "${CHORALIM_ASIO_SDK_DIR}" CHORALIM_ASIO_SDK_DIR_NORMALIZED)
        if(NOT IS_DIRECTORY "${CHORALIM_ASIO_SDK_DIR_NORMALIZED}")
            message(FATAL_ERROR "CHORALIM_ASIO_SDK_DIR does not exist: '${CHORALIM_ASIO_SDK_DIR}'")
        endif()
        if(NOT EXISTS "${CHORALIM_ASIO_SDK_DIR_NORMALIZED}/common/iasiodrv.h")
            message(FATAL_ERROR
                "CHORALIM_ASIO_SDK_DIR='${CHORALIM_ASIO_SDK_DIR}' does not look like an ASIO SDK "
                "(missing common/iasiodrv.h).")
        endif()
        set(CHORALIM_ASIO_ACTIVE ON)
        message(STATUS "Choralim: ASIO enabled (SDK: ${CHORALIM_ASIO_SDK_DIR_NORMALIZED})")
    endif()
endif()

function(choralim_configure_asio target)
    if(NOT TARGET ${target})
        message(FATAL_ERROR "choralim_configure_asio: '${target}' is not a target")
    endif()

    if(ARGC GREATER 1)
        set(_scope ${ARGV1})
    else()
        get_target_property(_type ${target} TYPE)
        if(_type STREQUAL "INTERFACE_LIBRARY")
            set(_scope INTERFACE)
        else()
            set(_scope PRIVATE)
        endif()
    endif()

    if(CHORALIM_ASIO_ACTIVE)
        target_compile_definitions(${target} ${_scope} JUCE_ASIO=1 JUCE_WASAPI=1)
        target_include_directories(${target} SYSTEM ${_scope} "${CHORALIM_ASIO_SDK_DIR_NORMALIZED}/common")
    else()
        target_compile_definitions(${target} ${_scope} JUCE_ASIO=0 JUCE_WASAPI=1)
    endif()
endfunction()
