// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <choralim/core/transcription.hpp>
#include <atomic>
#include <string>
#include <vector>

namespace choralim::app {

// Call once during application startup, before creating any plug-in helpers.
// Keep the key out of their inherited environment.
void initializeOpenAIReview();

// Main thread only, before starting a review. No key crosses the WebView.
[[nodiscard]] bool promptForReviewKey();

// Local configuration only. Neither function contacts OpenAI.
[[nodiscard]] bool openAIAvailable();
[[nodiscard]] std::string openAIModel();

struct ReviewFrame {
    double timeSec;
    std::string jpegBase64; // Bare base64 of an upright JPEG, without a data URL prefix.
};

// macOS worker thread only, after explicit consent. Sends up to 32 frames and
// calibration text. Timestamps stay local. Cancellation discards every batch.
// No visible contacts returns an empty vector. Failures throw std::runtime_error.
[[nodiscard]] std::vector<core::FretHint> reviewHands(
    const std::vector<ReviewFrame>& frames, const std::string& calibration,
    const std::atomic<bool>& cancel);

} // namespace choralim::app
