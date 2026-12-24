# SPDX-License-Identifier: Apache-2.0

juce_add_binary_data(ChoralimWebUI
    HEADER_NAME "ChoralimWebUI.h"
    NAMESPACE ChoralimWebUI
    SOURCES
        index.html
        ../docs/assets/mark.svg
        styles/tokens.css
        styles/studio.css
        styles/monitor.css
        styles/score.css
        styles/fretboard.css
        styles/tabmap.css
        src/fretboard.js
        src/tabmap.js
        src/workspaces.js
        src/hand.js
        styles/hand.css
        styles/neck.css
        src/neckLocator.js
        src/neckDetection.js
        src/performance.js
        src/webcamera.js
        src/media.js
        src/playback.js
        styles/playback.css
        styles/media.css
        styles/workspaces.css
        styles/performance.css
        src/bridge.js
        src/monitor.js
)

set_target_properties(ChoralimWebUI PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)
