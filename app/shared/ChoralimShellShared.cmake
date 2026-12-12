# SPDX-License-Identifier: GPL-3.0-or-later
#
# Header-only JUCE shell code shared by the standalone app (app/) and the DAW plugin (plugin/).
# Included by both CMakeLists so either target builds on its own.
include_guard(GLOBAL)

set(CHORALIM_SHELL_SHARED_DIR "${CMAKE_CURRENT_LIST_DIR}" CACHE INTERNAL "")
set(CHORALIM_SHELL_SHARED_HEADERS
    "${CMAKE_CURRENT_LIST_DIR}/choralim/shell/CalibrationBridge.h"
    "${CMAKE_CURRENT_LIST_DIR}/choralim/shell/CalibrationHost.h"
    "${CMAKE_CURRENT_LIST_DIR}/choralim/shell/ProfileStore.h"
    "${CMAKE_CURRENT_LIST_DIR}/choralim/shell/TapAWorker.h"
    "${CMAKE_CURRENT_LIST_DIR}/choralim/shell/VarHelpers.h"
    "${CMAKE_CURRENT_LIST_DIR}/choralim/shell/WebUiResources.h"
    CACHE INTERNAL "")
