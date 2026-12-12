// SPDX-License-Identifier: GPL-3.0-or-later
//
// Shared JUCE shell helpers (standalone app + DAW plugin): tolerant juce::var decoding for the
// WebView native bridge and UTF-8 string conversion. Message-thread code only.
#pragma once

#include <juce_core/juce_core.h>

#include <cmath>
#include <ctime>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>

namespace choralim::shell {

inline double finiteOr(double value, double fallback = 0.0) noexcept
{
    return std::isfinite(value) ? value : fallback;
}

/// Accepts JS numbers (int / double) and numeric strings; rejects NaN / Inf and non-numbers.
inline std::optional<double> numberFromVar(const juce::var& value)
{
    double number = 0.0;

    if (value.isDouble() || value.isInt() || value.isInt64())
        number = static_cast<double>(value);
    else if (value.isString()) {
        const auto text = value.toString().trim();
        if (text.isEmpty() || !text.containsOnly("+-.0123456789eE"))
            return std::nullopt;
        number = text.getDoubleValue();
    } else
        return std::nullopt;

    if (!std::isfinite(number))
        return std::nullopt;

    return number;
}

/// Accepts JS booleans, numbers and "true" / "false" / "1" / "0" strings.
inline std::optional<bool> boolFromVar(const juce::var& value)
{
    if (value.isBool() || value.isInt() || value.isInt64() || value.isDouble())
        return static_cast<bool>(value);

    if (value.isString()) {
        const auto text = value.toString().trim();
        if (text.equalsIgnoreCase("true") || text == "1")
            return true;
        if (text.equalsIgnoreCase("false") || text == "0")
            return false;
    }

    return std::nullopt;
}

/// Returns the first property of `names` present on a JS object, else a void var.
inline juce::var firstProperty(const juce::DynamicObject& obj, std::initializer_list<const char*> names)
{
    for (const auto* name : names) {
        if (obj.hasProperty(name))
            return obj.getProperty(name);
    }
    return {};
}

inline juce::String toJuceString(const std::string& text)
{
    return juce::String::fromUTF8(text.c_str(), static_cast<int>(text.size()));
}

inline juce::String toJuceString(std::string_view text)
{
    return juce::String::fromUTF8(text.data(), static_cast<int>(text.size()));
}

inline std::string toStdString(const juce::String& text)
{
    return text.toStdString(); // juce::String::toStdString() is UTF-8
}

inline std::string currentUtcIso8601()
{
    const std::time_t now = std::time(nullptr);
    std::tm utc {};
#if defined(_WIN32)
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    char buffer[32] {};
    if (std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &utc) > 0)
        return std::string { buffer };
    return {};
}

} // namespace choralim::shell
