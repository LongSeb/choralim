// SPDX-License-Identifier: GPL-3.0-or-later
// Run from the repository root after tools/video/build.sh
// build/video-proof/probe build/media-examples/ella.mp4 -0.14 0.75 0.474 0.802 build/media-examples/ella-hints.json
// build/video-proof/probe build/media-examples/ig.mp4 1.16 0.398 0.578 0.471 build/media-examples/ig-hints.json build/media-examples/ig-h264.mp4
#include "HandGeometry.h"
#include "HandAnnotations.h"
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
    if (argc != 7 && argc != 8 && argc != 5) {
        std::cerr << "Usage: probe movie x0 y0 x12 y12 hints.json [matching-video-transcode]\n";
        std::cerr << "   or: probe movie review.json hints.json frames.json\n";
        return 2;
    }
    try {
        const auto cwd = juce::File::getCurrentWorkingDirectory();
        const auto original = cwd.getChildFile(argv[1]);
        const auto video = argc == 8 ? cwd.getChildFile(argv[7]) : original;
        const auto audio = choralim::app::decodeMovieAudio(
            original, choralim::core::kAnalysisRate, choralim::core::kDefaultTakeSeconds);
        std::cout << audio.size() << " mono samples at 48 kHz, RMS "
                  << std::sqrt(std::inner_product(audio.begin(), audio.end(), audio.begin(), 0.0)
                               / static_cast<double>(audio.size())) << std::endl;
        const std::atomic<bool> cancel { false };
        using namespace choralim::app;
        std::optional<NeckLine> line;
        std::vector<choralim::core::FretHint> observations;
        if (argc == 5) {
            auto review = juce::JSON::parse(cwd.getChildFile(argv[2]));
            line = readLine(review["neck"]);
            if (!line) throw std::invalid_argument("Expected a neck calibration.");
            if (review.hasProperty("observations")) observations = parseHandAnnotations(review["observations"]);
        } else {
            line = NeckLine{std::stod(argv[2]), std::stod(argv[3]), std::stod(argv[4]), std::stod(argv[5])};
        }
        const auto result = analyzeHands(video,line,cancel,6,false,std::move(observations));
        juce::Array<juce::var> hints, frames;
        for (const auto& h : result.hints) hints.add(handData(h));
        for (const auto& f : result.frames) frames.add(handData(f.hint,&f.pose));
        auto write = [&](const char* path, const juce::Array<juce::var>& data) {
            if (!cwd.getChildFile(path).replaceWithText(juce::JSON::toString(juce::var(data),true,7)))
                throw std::runtime_error("Could not write tracking results.");
        };
        write(argc == 5 ? argv[3] : argv[6], hints);
        if (argc == 5) write(argv[4], frames);
        std::cout << frames.size() << " tracked poses, " << hints.size() << " hints. " << result.review << "\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
