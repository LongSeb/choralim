// SPDX-License-Identifier: GPL-3.0-or-later
// Run from the repository root after tools/video/build.sh
// build/video-proof/probe build/media-examples/ella.mp4 -0.14 0.75 0.474 0.802 build/media-examples/ella-hints.json
// build/video-proof/probe build/media-examples/ig.mp4 1.16 0.398 0.578 0.471 build/media-examples/ig-hints.json build/media-examples/ig-h264.mp4
#include "VideoAnalysis.h"
#include <choralim/core/take_limits.hpp>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>

int main(int argc, char** argv)
{
    if (argc != 7 && argc != 8) {
        std::cerr << "Usage: probe movie x0 y0 x12 y12 hints.json [matching-video-transcode]\n";
        return 2;
    }
    try {
        const auto cwd = juce::File::getCurrentWorkingDirectory();
        const auto original = cwd.getChildFile(argv[1]);
        const auto video = argc == 8 ? cwd.getChildFile(argv[7]) : original;
        const choralim::app::NeckLine line {
            std::stod(argv[2]), std::stod(argv[3]), std::stod(argv[4]), std::stod(argv[5])
        };
        const auto audio = choralim::app::decodeMovieAudio(
            original, choralim::core::kAnalysisRate, choralim::core::kDefaultTakeSeconds);
        std::cout << audio.size() << " mono samples at 48 kHz, RMS "
                  << std::sqrt(std::inner_product(audio.begin(), audio.end(), audio.begin(), 0.0)
                               / static_cast<double>(audio.size())) << std::endl;
        const std::atomic<bool> cancel { false };
        const auto hints = choralim::app::trackHands(video, line, cancel);
        std::ofstream out;
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out.open(argv[6]);
        out << std::setprecision(10) << "[";
        std::size_t usable = 0;
        double last = -1;
        for (const auto& hint : hints) {
            if (!(hint.timeSec > last && hint.timeSec >= 0 && hint.fret >= 0 && hint.fret <= 24
                  && hint.confidence > 0 && hint.confidence <= 1))
                throw std::runtime_error("Invalid or out-of-order hint.");
            if (hint.confidence >= 0.5)
                ++usable;
            out << (last < 0 ? "\n" : ",\n") << "  {\"timeSec\":" << hint.timeSec
                << ",\"fret\":" << hint.fret << ",\"confidence\":" << hint.confidence << "}";
            last = hint.timeSec;
        }
        out << "\n]\n";
        out.close();
        std::cout << hints.size() << " hints, " << usable << " with confidence >= 0.5\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
