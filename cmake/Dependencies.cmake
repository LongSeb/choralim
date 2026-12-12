# SPDX-License-Identifier: Apache-2.0
# ==============================================================================
# Choralim — Third-party dependencies (FetchContent)
#
#   JUCE 8      only when CHORALIM_BUILD_APP OR CHORALIM_BUILD_PLUGIN
#   WebView2    only on WIN32 with CHORALIM_ENABLE_WEBVIEW2 and JUCE fetched
#   Catch2 v3   only when CHORALIM_BUILD_TESTS
#
# Offline / local checkouts: pass -DFETCHCONTENT_SOURCE_DIR_JUCE=<path> or
# -DFETCHCONTENT_SOURCE_DIR_CATCH2=<path> (standard FetchContent overrides).
#
# Variables exported to the rest of the build:
#   CHORALIM_HAS_JUCE        TRUE when JUCE's juce_add_* functions are available
#   CHORALIM_HAS_WEBVIEW2    TRUE when JUCE can statically link WebView2
#                            (pass NEEDS_WEBVIEW2 TRUE only when this is TRUE)
#   CHORALIM_HAS_CATCH2      TRUE when Catch2::Catch2WithMain exists and
#                            include(Catch) / catch_discover_tests() work
# ==============================================================================

include_guard(GLOBAL)
include(FetchContent)

set(FETCHCONTENT_QUIET OFF CACHE BOOL "" )

set(CHORALIM_JUCE_GIT_TAG   "8.0.18-security" CACHE STRING "JUCE git tag to fetch")
set(CHORALIM_CATCH2_GIT_TAG "v3.16.1"         CACHE STRING "Catch2 git tag to fetch")
set(CHORALIM_WEBVIEW2_VERSION "1.0.2903.40"   CACHE STRING "Microsoft.Web.WebView2 NuGet package version")
mark_as_advanced(CHORALIM_JUCE_GIT_TAG CHORALIM_CATCH2_GIT_TAG CHORALIM_WEBVIEW2_VERSION)

set(CHORALIM_HAS_JUCE     FALSE)
set(CHORALIM_HAS_WEBVIEW2 FALSE)
set(CHORALIM_HAS_CATCH2   FALSE)

# ------------------------------------------------------------------------------
# Microsoft Edge WebView2 SDK (static loader) for JUCE 8 WebBrowserComponent
# ------------------------------------------------------------------------------
# JUCE's FindWebView2.cmake globs "${JUCE_WEBVIEW2_PACKAGE_LOCATION}/*Microsoft.Web.WebView2*"
# and expects <that dir>/build/native/include/WebView2.h, so the package is
# extracted to ${CMAKE_BINARY_DIR}/_deps/webview2/Microsoft.Web.WebView2.<ver>/.
function(_choralim_provide_webview2)
    if(DEFINED JUCE_WEBVIEW2_PACKAGE_LOCATION AND NOT JUCE_WEBVIEW2_PACKAGE_LOCATION STREQUAL "")
        file(GLOB _existing "${JUCE_WEBVIEW2_PACKAGE_LOCATION}/*Microsoft.Web.WebView2*")
        if(_existing)
            message(STATUS "Choralim: using WebView2 package from JUCE_WEBVIEW2_PACKAGE_LOCATION=${JUCE_WEBVIEW2_PACKAGE_LOCATION}")
            set(CHORALIM_HAS_WEBVIEW2 TRUE PARENT_SCOPE)
            return()
        endif()
        message(WARNING "JUCE_WEBVIEW2_PACKAGE_LOCATION='${JUCE_WEBVIEW2_PACKAGE_LOCATION}' contains no "
                        "*Microsoft.Web.WebView2* package directory; falling back to automatic download.")
    endif()

    set(_root    "${CMAKE_BINARY_DIR}/_deps/webview2")
    set(_pkg_dir "${_root}/Microsoft.Web.WebView2.${CHORALIM_WEBVIEW2_VERSION}")
    set(_header  "${_pkg_dir}/build/native/include/WebView2.h")

    if(NOT EXISTS "${_header}")
        set(_url "https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/${CHORALIM_WEBVIEW2_VERSION}")
        set(_archive "${_root}/Microsoft.Web.WebView2.${CHORALIM_WEBVIEW2_VERSION}.zip")

        # Pin the hash for the default version; custom versions are verified by TLS only.
        set(_hash_args "")
        if(CHORALIM_WEBVIEW2_VERSION STREQUAL "1.0.2903.40")
            set(_hash_args EXPECTED_HASH SHA256=ef128016dd1e51c59178c827ed5b8aa3322c57afa8675d930f8109505542ad74)
        endif()

        message(STATUS "Choralim: downloading Microsoft.Web.WebView2 ${CHORALIM_WEBVIEW2_VERSION} from NuGet")
        file(MAKE_DIRECTORY "${_root}")
        file(DOWNLOAD "${_url}" "${_archive}"
            TLS_VERIFY ON
            TIMEOUT 120
            INACTIVITY_TIMEOUT 30
            STATUS _status
            ${_hash_args})
        list(GET _status 0 _code)
        list(GET _status 1 _msg)

        if(NOT _code EQUAL 0)
            file(REMOVE "${_archive}")
            message(WARNING
                "Choralim: WebView2 NuGet download failed (${_code}: ${_msg}).\n"
                "WebBrowserComponent will be built without static WebView2 linking. To fix, either\n"
                "  - pass -DJUCE_WEBVIEW2_PACKAGE_LOCATION=<dir containing Microsoft.Web.WebView2.*>, or\n"
                "  - pass -DCHORALIM_ENABLE_WEBVIEW2=OFF to silence this warning.")
            return()
        endif()

        file(REMOVE_RECURSE "${_pkg_dir}")
        file(ARCHIVE_EXTRACT INPUT "${_archive}" DESTINATION "${_pkg_dir}")
        file(REMOVE "${_archive}")

        if(NOT EXISTS "${_header}")
            message(WARNING "Choralim: extracted WebView2 package is missing build/native/include/WebView2.h; "
                            "static WebView2 linking disabled.")
            return()
        endif()
    endif()

    set(JUCE_WEBVIEW2_PACKAGE_LOCATION "${_root}" CACHE PATH
        "Directory containing the Microsoft.Web.WebView2.* NuGet package (auto-populated by Choralim)" FORCE)
    set(CHORALIM_HAS_WEBVIEW2 TRUE PARENT_SCOPE)
    message(STATUS "Choralim: WebView2 SDK ready at ${_pkg_dir}")
endfunction()

# ------------------------------------------------------------------------------
# JUCE 8
# ------------------------------------------------------------------------------
if(CHORALIM_BUILD_APP OR CHORALIM_BUILD_PLUGIN)
    # Must be resolved before JUCE is added so FindWebView2 sees the cache entry.
    if(WIN32 AND CHORALIM_ENABLE_WEBVIEW2)
        _choralim_provide_webview2()
    endif()

    set(JUCE_BUILD_EXTRAS   OFF CACHE BOOL "" FORCE)
    set(JUCE_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(JUCE_ENABLE_MODULE_SOURCE_GROUPS ON CACHE BOOL "" FORCE)

    FetchContent_Declare(JUCE
        GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG        ${CHORALIM_JUCE_GIT_TAG}
        GIT_SHALLOW    TRUE
        GIT_PROGRESS   TRUE
        GIT_CONFIG     core.longpaths=true)
    FetchContent_MakeAvailable(JUCE)

    set(CHORALIM_HAS_JUCE TRUE)
endif()

# ------------------------------------------------------------------------------
# Catch2 v3
# ------------------------------------------------------------------------------
if(CHORALIM_BUILD_TESTS)
    set(CATCH_INSTALL_DOCS    OFF CACHE BOOL "" FORCE)
    set(CATCH_INSTALL_EXTRAS  OFF CACHE BOOL "" FORCE)
    set(CATCH_BUILD_TESTING   OFF CACHE BOOL "" FORCE)

    FetchContent_Declare(Catch2
        GIT_REPOSITORY https://github.com/catchorg/Catch2.git
        GIT_TAG        ${CHORALIM_CATCH2_GIT_TAG}
        GIT_SHALLOW    TRUE
        GIT_PROGRESS   TRUE)
    FetchContent_MakeAvailable(Catch2)

    # Enables include(Catch) + catch_discover_tests() in tests/.
    list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")
    set(CHORALIM_HAS_CATCH2 TRUE)
endif()
