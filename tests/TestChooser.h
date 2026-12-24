// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <utility>

namespace juce {
class TestChooser {
public:
    TestChooser(String, File, String, bool = false, bool = false) {}
    template <typename F> void launchAsync(int, F callback)
    {
        result = std::exchange(next, {});
        callback(*this);
    }
    File getResult() const { return result; }
    static inline File next;
    File result;
};

} // namespace juce
