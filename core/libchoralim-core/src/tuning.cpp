// SPDX-License-Identifier: Apache-2.0
#include "choralim/core/tuning.hpp"

#include <algorithm>
#include <cmath>

namespace choralim::core {

namespace {

constexpr std::array<TuningPreset, 8> kPresets{{
    {"e-standard", "E Standard", 6, {64, 59, 55, 50, 45, 40, 0}},
    {"drop-d", "Drop D", 6, {64, 59, 55, 50, 45, 38, 0}},
    {"eb-standard", "Eb Standard", 6, {63, 58, 54, 49, 44, 39, 0}},
    {"dadgad", "DADGAD", 6, {62, 57, 55, 50, 45, 38, 0}},
    {"open-g", "Open G", 6, {62, 59, 55, 50, 43, 38, 0}},
    {"drop-c", "Drop C", 6, {62, 57, 53, 48, 43, 36, 0}},
    {"b-standard-7", "B Standard (7-Str)", 7, {64, 59, 55, 50, 45, 40, 35}},
    {"drop-a-7", "Drop A (7-Str)", 7, {64, 59, 55, 50, 45, 40, 33}},
}};

constexpr std::size_t kDefaultPresetIndex = 0; // "e-standard"
constexpr std::uint8_t kMaxMidiNote = 127;

static_assert(kPresets[kDefaultPresetIndex].id == "e-standard");

constexpr bool presetsAreWellFormed() noexcept
{
    for (const TuningPreset& preset : kPresets) {
        if (preset.stringCount < 1 || preset.stringCount > preset.midiNotes.size())
            return false;
        for (std::size_t i = preset.stringCount; i < preset.midiNotes.size(); ++i) {
            if (preset.midiNotes[i] != 0)
                return false;
        }
    }
    return true;
}
static_assert(presetsAreWellFormed(), "Tuning presets: unused slots must be 0");

double sanitizeReference(double referenceA4Hz) noexcept
{
    return (std::isfinite(referenceA4Hz) && referenceA4Hz > 0.0) ? referenceA4Hz
                                                                 : Tuning::kDefaultReferenceA4Hz;
}

std::uint8_t nearestMidiNote(double hz, double referenceA4Hz) noexcept
{
    const double midi = std::round(Tuning::hzToMidi(hz, referenceA4Hz));
    return static_cast<std::uint8_t>(std::clamp(midi, 0.0, static_cast<double>(kMaxMidiNote)));
}

} // namespace

Tuning::Tuning() noexcept : Tuning(kDefaultPresetIndex, kDefaultReferenceA4Hz) {}

Tuning::Tuning(std::size_t presetIndex, double referenceA4Hz) noexcept
    : presetIndex_(presetIndex < kPresets.size() ? presetIndex : kDefaultPresetIndex)
{
    const TuningPreset& preset = kPresets[presetIndex_];
    midiNotes_ = preset.midiNotes;
    stringCount_ = preset.stringCount;
    setReferenceA4Hz(referenceA4Hz);
}

double Tuning::midiToHz(double midiNote, double referenceA4Hz) noexcept
{
    return sanitizeReference(referenceA4Hz) * std::exp2((midiNote - 69.0) / 12.0);
}

double Tuning::hzToMidi(double hz, double referenceA4Hz) noexcept
{
    if (!std::isfinite(hz) || hz <= 0.0)
        return 0.0;
    return 69.0 + 12.0 * std::log2(hz / sanitizeReference(referenceA4Hz));
}

std::span<const TuningPreset> Tuning::presets() noexcept
{
    return kPresets;
}

Tuning Tuning::fromPreset(std::string_view presetId, double referenceA4Hz)
{
    const auto it = std::find_if(kPresets.begin(), kPresets.end(),
                                 [presetId](const TuningPreset& p) { return p.id == presetId; });
    const std::size_t index =
        it != kPresets.end() ? static_cast<std::size_t>(it - kPresets.begin()) : kDefaultPresetIndex;
    return Tuning(index, referenceA4Hz);
}

std::uint8_t Tuning::stringCount() const noexcept
{
    return stringCount_;
}

double Tuning::referenceA4Hz() const noexcept
{
    return referenceA4Hz_;
}

void Tuning::setReferenceA4Hz(double hz) noexcept
{
    if (std::isnan(hz))
        return;
    referenceA4Hz_ = std::clamp(hz, kMinReferenceA4Hz, kMaxReferenceA4Hz);

    // Exact-Hz overrides are absolute; only their nearest-note labels move.
    for (std::size_t i = 0; i < static_cast<std::size_t>(stringCount_); ++i) {
        if (hzOverrides_[i] > 0.0)
            midiNotes_[i] = nearestMidiNote(hzOverrides_[i], referenceA4Hz_);
    }
}

void Tuning::setStringMidi(std::uint8_t stringNumber, std::uint8_t midiNote) noexcept
{
    if (stringNumber < 1 || stringNumber > stringCount_)
        return;
    const auto idx = static_cast<std::size_t>(stringNumber - 1);
    midiNotes_[idx] = std::min(midiNote, kMaxMidiNote);
    hzOverrides_[idx] = 0.0;
}

bool Tuning::setStringHz(std::uint8_t stringNumber, double targetHz) noexcept
{
    if (stringNumber < 1 || stringNumber > stringCount_)
        return false;
    if (!std::isfinite(targetHz) || targetHz < kMinStringHz || targetHz > kMaxStringHz)
        return false;
    const auto idx = static_cast<std::size_t>(stringNumber - 1);
    hzOverrides_[idx] = targetHz;
    midiNotes_[idx] = nearestMidiNote(targetHz, referenceA4Hz_);
    return true;
}

bool Tuning::hasStringHzOverride(std::uint8_t stringNumber) const noexcept
{
    if (stringNumber < 1 || stringNumber > stringCount_)
        return false;
    return hzOverrides_[static_cast<std::size_t>(stringNumber - 1)] > 0.0;
}

StringSpec Tuning::stringSpec(std::uint8_t stringNumber) const noexcept
{
    StringSpec spec;
    spec.stringNumber = stringNumber;

    if (stringNumber < 1 || stringNumber > stringCount_) {
        spec.midiNote = 0;
        spec.targetHz = 0.0;
        return spec;
    }

    const auto idx = static_cast<std::size_t>(stringNumber - 1);
    spec.midiNote = midiNotes_[idx];
    spec.targetHz = (hzOverrides_[idx] > 0.0)
        ? hzOverrides_[idx]
        : midiToHz(static_cast<double>(spec.midiNote), referenceA4Hz_);
    return spec;
}

bool Tuning::isCustom() const noexcept
{
    if (midiNotes_ != kPresets[presetIndex_].midiNotes)
        return true;
    return std::any_of(hzOverrides_.begin(), hzOverrides_.end(), [](double hz) { return hz > 0.0; });
}

std::string_view Tuning::presetId() const noexcept
{
    return kPresets[presetIndex_].id;
}

} // namespace choralim::core
