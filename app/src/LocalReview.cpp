// SPDX-License-Identifier: GPL-3.0-or-later
#include "OpenAIHandReview.h"

#include <cstdlib>
#include <stdexcept>

namespace choralim::app {

void initializeOpenAIReview()
{
    // Keep unrelated environment credentials out of child plug-in processes.
    unsetenv("OPENAI_API_KEY");
}

bool promptForReviewKey() { return false; }
bool openAIAvailable() { return false; }
std::string openAIModel() { return {}; }

std::vector<core::FretHint> reviewHands(const std::vector<ReviewFrame>&,
                                       const std::string&, const std::atomic<bool>&)
{
    throw std::runtime_error("Online review is disabled in this build.");
}

} // namespace choralim::app
