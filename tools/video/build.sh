#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Standalone macOS probe. Point JUCE_MODULES at an existing JUCE 8 modules directory.
set -eu
cd "$(dirname "$0")/../.."
out=build/video-proof
mkdir -p "$out"
modules=${JUCE_MODULES:-build/macos-arm64-release/_deps/juce-src/modules}
flags=(-std=c++20 -mmacosx-version-min=13.0 -DNDEBUG -DJUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1
       -DJUCE_USE_CURL=0 -I"$modules" -Icore/libchoralim-core/include -Iapp/src)
# ARC is local to VideoAnalysis.mm. JUCE itself uses manual reference counting.
clang++ "${flags[@]}" -c "$modules/juce_core/juce_core.mm" -o "$out/juce_core.o"
clang++ "${flags[@]}" -c "$modules/juce_core/juce_core_CompilationTime.cpp" -o "$out/time.o"
clang++ "${flags[@]}" -fobjc-arc -Wall -Wextra -O2 tools/video/probe.cpp app/src/VideoAnalysis.mm \
    "$out/juce_core.o" "$out/time.o" -framework Cocoa -framework Security -framework IOKit \
    -framework AVFoundation -framework Vision -framework CoreMedia -framework CoreVideo \
    -o "$out/probe"
