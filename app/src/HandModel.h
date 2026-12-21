// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace choralim::app {
struct HandPoint {
    float x{}, y{};
};

// MediaPipe order: wrist, then four joints per digit from thumb to little finger.
// Confidence is the network's hand-presence score, not fingertip accuracy.
struct HandPose {
    std::array<HandPoint, 21> points{};
    float confidence{};
    // The apparent index/little finger ordering conflicted with the neck.
    // Digit labels are tentative and the thumb may be occluded.
    bool ambiguous{};
};

// One instance per movie, used sequentially on a worker. The input is the
// complete upright BGRA8 frame. ROI and outputs use normalized full-image
// coordinates, top left origin. A landmark can extend beyond a cropped frame.
class HandModel {
public:
    explicit HandModel(const std::filesystem::path& modelFolder);
    ~HandModel();
    // Optional direction from nut to bridge in normalized image coordinates.
    // A zero vector disables guitar-specific orientation disambiguation.
    void setNeckAxis(float dx, float dy) noexcept;
    [[nodiscard]] std::vector<HandPose> detect(const std::uint8_t* bgra, int width, int height, int rowBytes,
                                              float x0 = 0, float y0 = 0, float x1 = 1, float y1 = 1);
    // A recovery scan uses smaller overlapping crops, without updating
    // normal tracking state or propagating a less certain detection.
    [[nodiscard]] std::vector<HandPose> rescan(const std::uint8_t* bgra, int width, int height, int rowBytes,
                                              float x0, float y0, float x1, float y1);
    void reset() noexcept;
private:
    std::vector<HandPose> run(const std::uint8_t*, int, int, int, float, float, float, float, bool);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace choralim::app
