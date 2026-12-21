// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <choralim/core/transcription.hpp>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace choralim::app {
namespace hand_annotation_detail {

inline void checkFields(const juce::var& value, std::initializer_list<juce::Identifier> allowed)
{
    const auto* object = value.getDynamicObject();
    if (!object)
        throw std::invalid_argument("Expected a hand annotation object");
    for (const auto& field : object->getProperties())
        if (std::find(allowed.begin(), allowed.end(), field.name) == allowed.end())
            throw std::invalid_argument("Unknown hand annotation field: " + field.name.toString().toStdString());
}

inline double number(const juce::var& object, const char* key, double low, double high)
{
    const auto& value = object[key];
    if (!(value.isInt() || value.isInt64() || value.isDouble()))
        throw std::invalid_argument(std::string("Expected numeric hand annotation field: ") + key);
    const double result = static_cast<double>(value);
    if (!std::isfinite(result) || result < low || result > high)
        throw std::invalid_argument(std::string("Hand annotation field out of range: ") + key);
    return result;
}

inline core::FretHint parseFrame(const juce::var& frame, bool allowLegacy)
{
    checkFields(frame, {"timeSec", "fret", "confidence", "contacts"});
    core::FretHint hint;
    hint.timeSec = number(frame, "timeSec", 0, std::numeric_limits<double>::max());
    const auto* contacts = frame["contacts"].getArray();
    if (allowLegacy && !frame.hasProperty("contacts")) {
        hint.fret = number(frame, "fret", 0, 24);
        hint.confidence = number(frame, "confidence", 0, 1);
        return hint;
    }
    if (!contacts || contacts->isEmpty() || contacts->size() > 4)
        throw std::invalid_argument("Expected one to four finger contacts per frame");

    double fretSum = 0, strongest = 0;
    for (const auto& entry : *contacts) {
        checkFields(entry, {"finger", "fret", "confidence", "stringNumber", "stringConfidence"});
        const auto finger = number(entry, "finger", 1, 4);
        if (std::trunc(finger) != finger)
            throw std::invalid_argument("Expected an integer finger number from 1 to 4");
        auto& contact = hint.contacts[static_cast<std::size_t>(finger) - 1];
        if (contact.fret != 0)
            throw std::invalid_argument("Duplicate finger in hand annotation frame");
        contact.fret = number(entry, "fret", 1, 24);
        contact.confidence = number(entry, "confidence", 0, 1);
        contact.stringNumber = number(entry, "stringNumber", 0, 7);
        if (contact.stringNumber > 0 && contact.stringNumber < 1)
            throw std::invalid_argument("Expected stringNumber 0 (unknown) or 1 to 7");
        contact.stringConfidence = entry.hasProperty("stringConfidence")
            ? number(entry, "stringConfidence", 0, 1)
            : (contact.stringNumber == 0 ? 0 : contact.confidence);
        if (contact.stringNumber == 0 && contact.stringConfidence != 0)
            throw std::invalid_argument("Unknown string requires zero stringConfidence");
        fretSum += contact.fret;
        strongest = std::max(strongest, contact.confidence);
    }
    hint.fret = frame.hasProperty("fret") ? number(frame, "fret", 0, 24) : fretSum / contacts->size();
    hint.confidence = frame.hasProperty("confidence") ? number(frame, "confidence", 0, 1) : strongest;
    return hint;
}

} // namespace hand_annotation_detail

/// Parse timed fingertip observations. Only the CLI accepts legacy centre-only frames.
[[nodiscard]] inline std::vector<core::FretHint> parseHandAnnotations(const juce::var& entries,
                                                                     bool allowLegacy = false)
{
    const auto* frames = entries.getArray();
    if (!frames || frames->size() > 9000)
        throw std::invalid_argument("Expected an array of at most 9000 hand annotation frames");
    std::vector<core::FretHint> hints;
    hints.reserve(static_cast<std::size_t>(frames->size()));
    for (const auto& frame : *frames) {
        try {
            hints.push_back(hand_annotation_detail::parseFrame(frame, allowLegacy));
        } catch (const std::invalid_argument& error) {
            throw std::invalid_argument("Frame " + std::to_string(hints.size() + 1) + ": " + error.what());
        }
    }
    return hints;
}

} // namespace choralim::app
