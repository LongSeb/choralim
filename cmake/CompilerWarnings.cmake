# SPDX-License-Identifier: Apache-2.0
# ==============================================================================
# Choralim — Compiler warnings & RealtimeSanitizer helpers
#
#   choralim_apply_compiler_warnings(<target>)
#       Strict warnings for Choralim-owned targets only. Never apply to JUCE /
#       Catch2 / ONNX targets. Third-party headers should be consumed as SYSTEM
#       includes so their warnings stay out of our builds.
#
#   choralim_apply_rt_sanitizer(<target>)
#       Adds -fsanitize=realtime (compile + link) when CHORALIM_ENABLE_RTSAN=ON
#       and the compiler is a Clang that supports it (LLVM 20+). Also defines
#       CHORALIM_RTSAN=1 so sources can gate [[clang::nonblocking]] annotations.
#
# Interface libraries receive the flags as INTERFACE usage requirements;
# every other target type receives them PRIVATE.
# ==============================================================================

include_guard(GLOBAL)

option(CHORALIM_WARNINGS_AS_ERRORS
    "Treat warnings as errors on Choralim-owned targets (never on third-party code)" OFF)

function(_choralim_scope_for target out_var)
    get_target_property(_type ${target} TYPE)
    if(_type STREQUAL "INTERFACE_LIBRARY")
        set(${out_var} INTERFACE PARENT_SCOPE)
    else()
        set(${out_var} PRIVATE PARENT_SCOPE)
    endif()
endfunction()

function(choralim_apply_compiler_warnings target)
    if(NOT TARGET ${target})
        message(FATAL_ERROR "choralim_apply_compiler_warnings: '${target}' is not a target")
    endif()
    _choralim_scope_for(${target} _scope)

    if(MSVC)
        # Covers cl.exe and clang-cl (MSVC-style command line).
        set(_flags /W4 /permissive- /utf-8 /Zc:__cplusplus)
        if(CHORALIM_WARNINGS_AS_ERRORS)
            list(APPEND _flags /WX)
        endif()
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        set(_flags -Wall -Wextra -Wpedantic)
        if(CHORALIM_WARNINGS_AS_ERRORS)
            list(APPEND _flags -Werror)
        endif()
    else()
        message(WARNING "choralim_apply_compiler_warnings: unknown compiler '${CMAKE_CXX_COMPILER_ID}', no warnings applied")
        return()
    endif()

    target_compile_options(${target} ${_scope} ${_flags})
endfunction()

function(choralim_apply_rt_sanitizer target)
    if(NOT CHORALIM_ENABLE_RTSAN)
        return()
    endif()
    if(NOT TARGET ${target})
        message(FATAL_ERROR "choralim_apply_rt_sanitizer: '${target}' is not a target")
    endif()

    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        message(WARNING "CHORALIM_ENABLE_RTSAN=ON requires a GNU-style Clang (LLVM 20+); "
                        "'${target}' will be built without RealtimeSanitizer.")
        return()
    endif()

    # Probe once per build tree whether the toolchain can compile *and* link RTSan.
    if(NOT DEFINED CACHE{CHORALIM_HAVE_RTSAN})
        include(CheckCXXSourceCompiles)
        set(CMAKE_REQUIRED_FLAGS "-fsanitize=realtime")
        set(CMAKE_REQUIRED_LINK_OPTIONS "-fsanitize=realtime")
        set(CMAKE_REQUIRED_QUIET ON)
        check_cxx_source_compiles(
            "void f() [[clang::nonblocking]] {} int main() { f(); return 0; }"
            CHORALIM_HAVE_RTSAN)
        unset(CMAKE_REQUIRED_FLAGS)
        unset(CMAKE_REQUIRED_LINK_OPTIONS)
        unset(CMAKE_REQUIRED_QUIET)
    endif()

    if(NOT CHORALIM_HAVE_RTSAN)
        message(WARNING "CHORALIM_ENABLE_RTSAN=ON but ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} "
                        "cannot build -fsanitize=realtime (needs upstream LLVM 20+). '${target}' is not instrumented.")
        return()
    endif()

    _choralim_scope_for(${target} _scope)
    get_target_property(_target_type ${target} TYPE)
    set(_link_scope ${_scope})
    if(_target_type STREQUAL "STATIC_LIBRARY")
        set(_link_scope PUBLIC)
    endif()
    target_compile_options(${target} ${_scope} -fsanitize=realtime -fno-omit-frame-pointer)
    target_link_options(${target} ${_link_scope} -fsanitize=realtime)
    target_compile_definitions(${target} ${_scope} CHORALIM_RTSAN=1)
endfunction()
