# SPDX-License-Identifier: GPL-3.0-or-later
#
# Out-of-process plugin sandbox helpers (Milestone 2.1 scaffolding).
#
#   choralim-scanner      VST3 / AU / CLAP discovery in a throwaway process, so a plugin that
#                         crashes while being scanned never takes the studio down.
#   choralim-plugin-host  Crash-isolated Tap B monitor-chain runner (shared-memory audio + IPC).
#
# Milestone 1.1 ships pure C++20 console stubs (no JUCE) that answer --version and --protocol so
# the app, CI, and installers can already locate and handshake with the helper binaries.

function(_choralim_add_host_tool target source)
    add_executable(${target} ${source})
    target_link_libraries(${target} PRIVATE choralim::core)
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

_choralim_add_host_tool(choralim-scanner scanner/main.cpp)
_choralim_add_host_tool(choralim-plugin-host worker/main.cpp)
