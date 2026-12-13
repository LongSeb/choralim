// SPDX-License-Identifier: GPL-3.0-or-later
//
// CalibrationBridge — the single implementation of the M1.2 per-string calibration WebView
// contract, shared by the standalone app (MainComponent) and the DAW plugin (ChoralimPluginEditor).
//
// Native functions registered by CalibrationBridge::addNativeFunctions():
//   getCalibrationState()            -> CalibrationState (with savedProfiles)
//   configureCalibration(config)     -> CalibrationState
//   startCalibration()               -> CalibrationState
//   cancelCalibration()              -> CalibrationState
//   skipNoiseFloor()                 -> CalibrationState
//   selectCalibrationString(n)       -> CalibrationState        n: 1 = highest string
//   retryCalibrationString()         -> CalibrationState
//   saveCalibrationProfile(name)     -> { ok, error, profileId, savedProfiles, calibration }
//   loadCalibrationProfile(id)       -> { ok, error, profileId, savedProfiles, calibration }
//   listCalibrationProfiles()        -> [ProfileMeta]
// Events (emitted by the owners' 30 Hz timer): "calibration" -> CalibrationState (no savedProfiles).
//
// configure config keys (all optional; omitted keys keep the session's current value):
//   presetId, stringCount (6|7), referenceA4Hz [415, 466],
//   strings: [{ stringNumber (1 = highest; alias stringIndex), midiNote [0,127],
//               targetHz [20, 1400] (exact override only when > 0.01 cent off 12-TET) }]
//   midiNotes: [n1..nN] (String 1 first), customMidis (legacy: array/object/[{stringIndex,midiNote}])
//   enableFret12Pass (alias includeFret12Pass), plucksPerString [1, 3],
//   instrumentName, scaleLengthMm [450, 900], pickupLabel (alias pickupPositionLabel)
//
// Threading: message thread only (WebView native functions and the owners' juce::Timer).
#pragma once

#include "choralim/shell/CalibrationHost.h"
#include "choralim/shell/ProfileStore.h"
#include "choralim/shell/VarHelpers.h"

#include <choralim/core/calibration_session.hpp>
#include <choralim/core/guitar_profile.hpp>
#include <choralim/core/tuning.hpp>

#include <juce_core/juce_core.h>
#include <juce_gui_extra/juce_gui_extra.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace choralim::shell {

inline constexpr double kMinTargetHz = core::Tuning::kMinStringHz; // 20 Hz
inline constexpr double kMaxTargetHz = core::Tuning::kMaxStringHz; // 1400 Hz
/// A target within this many cents of its 12-TET note is the note itself, not an Hz override.
inline constexpr double kHzOverrideThresholdCents = 0.01;

namespace detail {

/// Applies an exact-Hz target only when it is not simply the 12-TET pitch of the string's note,
/// so preset/MIDI tunings never carry redundant overrides.
inline void setStringHzIfOverride(core::Tuning& tuning, std::uint8_t stringNumber, double hz)
{
    const auto spec = tuning.stringSpec(stringNumber);
    if (spec.midiNote == 0 || !(hz > 0.0))
        return;
    const double tetHz = core::Tuning::midiToHz(static_cast<double>(spec.midiNote), tuning.referenceA4Hz());
    if (std::abs(1200.0 * std::log2(hz / tetHz)) > kHzOverrideThresholdCents)
        tuning.setStringHz(stringNumber, hz);
}

inline double profileStringTargetHz(const core::StringCalibrationProfile& s, double referenceA4Hz)
{
    if (std::isfinite(s.targetHz) && s.targetHz > 0.0)
        return s.targetHz;
    return core::Tuning::midiToHz(static_cast<double>(s.midiNote), referenceA4Hz);
}

inline std::uint64_t fnv1a(std::uint64_t hash, double value) noexcept
{
    std::uint64_t bits = 0;
    static_assert(sizeof(bits) == sizeof(value));
    std::memcpy(&bits, &value, sizeof(bits));
    for (int i = 0; i < 8; ++i) {
        hash ^= (bits >> (8 * i)) & 0xffu;
        hash *= 1099511628211ull;
    }
    return hash;
}

inline std::uint64_t partialsSignature(const std::vector<core::PartialMeasurement>& partials) noexcept
{
    std::uint64_t hash = 1469598103934665603ull ^ partials.size();
    for (const auto& p : partials) {
        hash = fnv1a(hash, p.measuredHz);
        hash = fnv1a(hash, p.amplitudeRelDb);
    }
    return hash;
}

inline int clampInt(double value, int lo, int hi)
{
    return std::clamp(static_cast<int>(std::lround(value)), lo, hi);
}

} // namespace detail

//==============================================================================================
// Tuning helpers
//==============================================================================================
inline const char* phaseToString(core::CalibrationPhase phase) noexcept
{
    switch (phase) {
        case core::CalibrationPhase::Idle:        return "idle";
        case core::CalibrationPhase::NoiseFloor:  return "noise_floor";
        case core::CalibrationPhase::OpenPluck:   return "open_pluck";
        case core::CalibrationPhase::Fret12Pluck: return "fret12_pluck";
        case core::CalibrationPhase::Completed:   return "completed";
    }
    return "idle";
}

inline core::Tuning presetTuningForCount(std::string_view presetId, int stringCount, double referenceA4Hz)
{
    auto tuning = core::Tuning::fromPreset(presetId, referenceA4Hz);
    if (static_cast<int>(tuning.stringCount()) != stringCount)
        tuning = core::Tuning::fromPreset(stringCount == 7 ? "b-standard-7" : "e-standard", referenceA4Hz);
    return tuning;
}

/// Reconstructs the session tuning (preset + per-string overrides) from a profile.
inline core::Tuning tuningFromProfile(const core::GuitarProfile& profile)
{
    const double referenceA4 = profile.instrument.referenceA4Hz > 0.0 ? profile.instrument.referenceA4Hz
                                                                       : core::Tuning::kDefaultReferenceA4Hz;
    const int count = profile.instrument.stringCount == 7 ? 7 : 6;
    auto tuning = presetTuningForCount(profile.instrument.tuningPresetId, count, referenceA4);

    for (const auto& s : profile.strings) {
        tuning.setStringMidi(s.stringIndex, s.midiNote);
        detail::setStringHzIfOverride(tuning, s.stringIndex, detail::profileStringTargetHz(s, referenceA4));
    }
    return tuning;
}

//==============================================================================================
// Serialization: core -> WebView JSON
//==============================================================================================
/// Infers the harmonic number of a stored partial (profiles store only present harmonics, so the
/// array index is not the harmonic number) from the stiff-string model f_n = n f0 sqrt(1 + B n^2).
inline int inferHarmonicNumber(double partialHz, double f0Hz, double fletcherB) noexcept
{
    if (!(f0Hz > 0.0) || !(partialHz > 0.0))
        return 0;

    const double b = (std::isfinite(fletcherB) && fletcherB > 0.0) ? fletcherB : 0.0;
    int best = 1;
    double bestError = std::numeric_limits<double>::max();
    for (int n = 1; n <= 64; ++n) {
        const double predicted = n * f0Hz * std::sqrt(1.0 + b * n * n);
        const double error = std::abs(predicted - partialHz);
        if (error < bestError) {
            bestError = error;
            best = n;
        }
    }
    return best;
}

inline juce::var serializeProfileString(const core::StringCalibrationProfile& s, double referenceA4Hz)
{
    juce::DynamicObject::Ptr so { new juce::DynamicObject() };
    so->setProperty("stringIndex", static_cast<int>(s.stringIndex));
    so->setProperty("label", !s.label.empty() ? toJuceString(s.label) : toJuceString(core::midiNoteToLabel(s.midiNote)));
    so->setProperty("midiNote", static_cast<int>(s.midiNote));
    so->setProperty("targetHz", finiteOr(detail::profileStringTargetHz(s, referenceA4Hz), 0.0));
    so->setProperty("f0Hz", finiteOr(s.f0Hz, 0.0)); // measured when calibrated, else the target prior
    so->setProperty("fletcherB0", finiteOr(s.fletcherB0, 0.0));
    so->setProperty("logB0Std", finiteOr(s.logB0Std, 0.0));
    so->setProperty("fretScalingGamma", finiteOr(s.fretScalingGamma, 2.0));
    so->setProperty("spectralTiltDbPerOct", finiteOr(s.spectralTiltDbPerOct, 0.0));
    so->setProperty("spectralCentroidHz", finiteOr(s.spectralCentroidHz, 0.0));
    so->setProperty("attackHfRatioDb", finiteOr(s.attackHfRatioDb, 0.0));
    so->setProperty("attackRiseMs", finiteOr(s.attackRiseMs, 0.0));
    so->setProperty("frettedDampingDeltaDbPerS", finiteOr(s.frettedDampingDeltaDbPerS, 0.0));
    so->setProperty("constructionInferred", toJuceString(s.constructionInferred));
    so->setProperty("calibrated", s.calibrated);

    // Per-string aggregated partials (median over accepted takes), same shape as lastPartials.
    juce::Array<juce::var> partials;
    for (std::size_t i = 0; i < s.partialFrequenciesHz.size(); ++i) {
        const double measuredHz = s.partialFrequenciesHz[i];
        const int n = inferHarmonicNumber(measuredHz, s.f0Hz, s.fletcherB0);
        if (n <= 0)
            continue;

        const double idealHz = n * s.f0Hz;
        juce::DynamicObject::Ptr po { new juce::DynamicObject() };
        po->setProperty("n", n);
        po->setProperty("measuredHz", finiteOr(measuredHz, 0.0));
        po->setProperty("idealHz", finiteOr(idealHz, 0.0));
        po->setProperty("centsStretch", idealHz > 0.0 ? finiteOr(1200.0 * std::log2(measuredHz / idealHz), 0.0) : 0.0);
        po->setProperty("amplitudeRelDb",
                        i < s.partialAmplitudesRelDb.size() ? finiteOr(s.partialAmplitudesRelDb[i], -120.0) : -120.0);
        po->setProperty("decayDbPerS",
                        i < s.partialDecayDbPerS.size() ? finiteOr(s.partialDecayDbPerS[i], 0.0) : 0.0);
        partials.add(juce::var { po.get() });
    }
    so->setProperty("partials", partials);
    return juce::var { so.get() };
}

inline juce::var serializeProfile(const core::GuitarProfile& profile)
{
    const double referenceA4 = finiteOr(profile.instrument.referenceA4Hz, 440.0);

    juce::DynamicObject::Ptr prof { new juce::DynamicObject() };
    prof->setProperty("schemaVersion", toJuceString(profile.schemaVersion));
    prof->setProperty("profileId", toJuceString(profile.profileId));
    prof->setProperty("createdUtc", toJuceString(profile.createdUtc));
    prof->setProperty("instrumentName", toJuceString(profile.instrument.name));
    prof->setProperty("stringCount", static_cast<int>(profile.instrument.stringCount));
    prof->setProperty("scaleLengthMm", finiteOr(profile.instrument.scaleLengthMm, 635.0));
    prof->setProperty("pickupPositionLabel", toJuceString(profile.instrument.pickupPositionLabel));
    prof->setProperty("estimatedPickupRatioXpL0", finiteOr(profile.instrument.estimatedPickupRatioXpL0, 0.14));
    prof->setProperty("referenceA4Hz", referenceA4);
    prof->setProperty("tuningPresetId", toJuceString(profile.instrument.tuningPresetId));
    prof->setProperty("isCustom", tuningFromProfile(profile).isCustom());
    prof->setProperty("sampleRateHz", finiteOr(profile.inputEnvironment.sampleRateHz, 0.0));
    prof->setProperty("noiseFloorDbfs", finiteOr(static_cast<double>(profile.inputEnvironment.noiseFloorDbfs), -80.0));
    prof->setProperty("mainsHumHz", finiteOr(profile.inputEnvironment.mainsHumHz, 60.0));
    prof->setProperty("mainsHumDbfs", finiteOr(static_cast<double>(profile.inputEnvironment.mainsHumDbfs), -80.0));
    prof->setProperty("fullyCalibrated", profile.isFullyCalibrated());

    juce::Array<juce::var> stringsArray;
    for (const auto& s : profile.strings)
        stringsArray.add(serializeProfileString(s, referenceA4));
    prof->setProperty("strings", stringsArray);

    return juce::var { prof.get() };
}

struct SnapshotContext {
    CalibrationOptions options;
    juce::String activeProfileId;
    int lastPartialsStringNumber = 0; // 0 = unknown / no partials yet
    const juce::Array<juce::var>* savedProfiles = nullptr;
};

inline juce::var serializeCalibrationSnapshot(const core::CalibrationSnapshot& snapshot, const SnapshotContext& context)
{
    juce::DynamicObject::Ptr root { new juce::DynamicObject() };
    root->setProperty("phase", phaseToString(snapshot.phase));
    root->setProperty("active", snapshot.active);
    root->setProperty("noiseFloorProgress", finiteOr(snapshot.noiseFloorProgress, 0.0));
    root->setProperty("captureProgress", finiteOr(snapshot.captureProgress, 0.0));
    root->setProperty("activeStringNumber", static_cast<int>(snapshot.activeStringNumber));
    root->setProperty("plucksCompletedForString", snapshot.plucksCompletedForString);
    root->setProperty("plucksRequiredForString", snapshot.plucksRequiredForString);
    root->setProperty("statusMessage", toJuceString(snapshot.statusMessage));
    root->setProperty("captureHint", toJuceString(snapshot.captureHint));
    root->setProperty("lastRejectionReason", toJuceString(snapshot.lastRejectionReason));

    // Host-persisted options (not part of core::CalibrationSnapshot). enableFret12Pass is canonical;
    // includeFret12Pass is the same value under the core CalibrationConfig name.
    root->setProperty("enableFret12Pass", context.options.enableFret12Pass);
    root->setProperty("includeFret12Pass", context.options.enableFret12Pass);
    root->setProperty("plucksPerString", context.options.plucksPerString);
    root->setProperty("activeProfileId", context.activeProfileId);

    juce::DynamicObject::Ptr tuner { new juce::DynamicObject() };
    tuner->setProperty("valid", snapshot.liveTuner.valid);
    tuner->setProperty("frequencyHz", finiteOr(snapshot.liveTuner.frequencyHz, 0.0));
    tuner->setProperty("midiNote", finiteOr(snapshot.liveTuner.midiNote, 0.0));
    tuner->setProperty("centsOffset", finiteOr(snapshot.liveTuner.centsOffset, 0.0));
    tuner->setProperty("clarity", finiteOr(static_cast<double>(snapshot.liveTuner.clarity), 0.0));
    tuner->setProperty("rmsDb", finiteOr(static_cast<double>(snapshot.liveTuner.rmsDb), -120.0));
    root->setProperty("liveTuner", juce::var { tuner.get() });

    juce::Array<juce::var> partialsArray;
    for (const auto& p : snapshot.lastPartials) {
        juce::DynamicObject::Ptr po { new juce::DynamicObject() };
        po->setProperty("n", p.harmonicNumber);
        po->setProperty("measuredHz", finiteOr(p.measuredHz, 0.0));
        po->setProperty("idealHz", finiteOr(p.idealHz, 0.0));
        po->setProperty("centsStretch", finiteOr(p.centsStretch, 0.0));
        po->setProperty("amplitudeRelDb", finiteOr(p.amplitudeRelDb, -120.0));
        po->setProperty("snrDb", finiteOr(p.snrDb, 0.0));
        po->setProperty("decayDbPerS", finiteOr(p.decayDbPerS, 0.0));
        partialsArray.add(juce::var { po.get() });
    }
    root->setProperty("lastPartials", partialsArray);
    root->setProperty("lastPartialsStringNumber", context.lastPartialsStringNumber);

    root->setProperty("profile", serializeProfile(snapshot.profile));

    if (context.savedProfiles != nullptr)
        root->setProperty("savedProfiles", *context.savedProfiles);

    return juce::var { root.get() };
}

//==============================================================================================
// Parsing: WebView JSON -> core::CalibrationConfig
//==============================================================================================
inline void applyStringOverride(core::Tuning& tuning, int stringNumber, std::optional<double> midi, std::optional<double> hz)
{
    if (stringNumber < 1 || stringNumber > static_cast<int>(tuning.stringCount()))
        return;

    const auto sn = static_cast<std::uint8_t>(stringNumber);
    if (midi.has_value())
        tuning.setStringMidi(sn, static_cast<std::uint8_t>(detail::clampInt(*midi, 0, 127)));

    if (hz.has_value() && *hz > 0.0) {
        const double clampedHz = std::clamp(*hz, kMinTargetHz, kMaxTargetHz);
        if (!midi.has_value()) {
            // Hz only: the label note becomes the nearest 12-TET note.
            const double nearest = core::Tuning::hzToMidi(clampedHz, tuning.referenceA4Hz());
            tuning.setStringMidi(sn, static_cast<std::uint8_t>(detail::clampInt(nearest, 0, 127)));
        }
        detail::setStringHzIfOverride(tuning, sn, clampedHz);
    }
}

/// Builds the next session config from a (possibly partial) WebView config object. Omitted keys
/// keep the current session values, so e.g. { pickupLabel } alone never resets a custom tuning.
inline std::pair<core::CalibrationConfig, CalibrationOptions>
parseCalibrationConfig(const juce::var& configVar,
                       const core::CalibrationSnapshot& current,
                       CalibrationOptions options)
{
    const auto& currentProfile = current.profile;

    core::CalibrationConfig config {};
    config.tuning = tuningFromProfile(currentProfile);
    config.instrumentName = currentProfile.instrument.name;
    config.scaleLengthMm = currentProfile.instrument.scaleLengthMm > 0.0 ? currentProfile.instrument.scaleLengthMm : 635.0;
    config.pickupLabel = currentProfile.instrument.pickupPositionLabel;

    const auto* obj = configVar.getDynamicObject();
    if (obj == nullptr) {
        config.plucksPerString = options.plucksPerString;
        config.includeFret12Pass = options.enableFret12Pass;
        return { config, options };
    }

    double referenceA4 = config.tuning.referenceA4Hz();
    if (const auto hz = numberFromVar(obj->getProperty("referenceA4Hz")))
        referenceA4 = std::clamp(*hz, core::Tuning::kMinReferenceA4Hz, core::Tuning::kMaxReferenceA4Hz);

    int stringCount = static_cast<int>(config.tuning.stringCount());
    if (const auto count = numberFromVar(obj->getProperty("stringCount")))
        stringCount = detail::clampInt(*count, 6, 7);

    const auto presetId = obj->getProperty("presetId").toString().trim();
    if (presetId.isNotEmpty() && presetId != "custom") {
        config.tuning = presetTuningForCount(presetId.toStdString(), stringCount, referenceA4);
    } else if (static_cast<int>(config.tuning.stringCount()) != stringCount) {
        config.tuning = presetTuningForCount({}, stringCount, referenceA4);
    } else {
        config.tuning.setReferenceA4Hz(referenceA4);
    }

    // midiNotes: String 1 (highest) first.
    if (const auto* arr = obj->getProperty("midiNotes").getArray(); arr != nullptr && arr->size() == stringCount) {
        for (int i = 0; i < arr->size(); ++i)
            applyStringOverride(config.tuning, i + 1, numberFromVar(arr->getReference(i)), std::nullopt);
    }

    // customMidis (legacy M1.2 draft): [{stringIndex|stringNumber, midiNote}], { "1": 64, ... } or a
    // flat 6/7 array in either order.
    const auto customVar = obj->getProperty("customMidis");
    if (const auto* arr = customVar.getArray(); arr != nullptr && !arr->isEmpty()) {
        if (arr->getReference(0).isObject()) {
            for (const auto& item : *arr) {
                if (const auto* itemObj = item.getDynamicObject()) {
                    const auto sn = numberFromVar(firstProperty(*itemObj, { "stringNumber", "stringIndex" }));
                    if (sn.has_value())
                        applyStringOverride(config.tuning, detail::clampInt(*sn, 0, 8),
                                            numberFromVar(itemObj->getProperty("midiNote")),
                                            numberFromVar(itemObj->getProperty("targetHz")));
                }
            }
        } else if (arr->size() == stringCount) {
            std::vector<double> midis;
            for (const auto& item : *arr) {
                if (const auto v = numberFromVar(item))
                    midis.push_back(*v);
            }
            if (static_cast<int>(midis.size()) == stringCount) {
                const bool lowestFirst = midis.front() < midis.back();
                for (int i = 0; i < stringCount; ++i)
                    applyStringOverride(config.tuning, lowestFirst ? stringCount - i : i + 1,
                                        midis[static_cast<std::size_t>(i)], std::nullopt);
            }
        }
    } else if (const auto* mapObj = customVar.getDynamicObject()) {
        for (const auto& prop : mapObj->getProperties())
            applyStringOverride(config.tuning, prop.name.toString().getIntValue(), numberFromVar(prop.value), std::nullopt);
    }

    // strings: canonical explicit per-string targets, applied last so they win.
    if (const auto* arr = obj->getProperty("strings").getArray()) {
        for (const auto& item : *arr) {
            if (const auto* itemObj = item.getDynamicObject()) {
                const auto sn = numberFromVar(firstProperty(*itemObj, { "stringNumber", "stringIndex" }));
                if (sn.has_value())
                    applyStringOverride(config.tuning, detail::clampInt(*sn, 0, 8),
                                        numberFromVar(itemObj->getProperty("midiNote")),
                                        numberFromVar(itemObj->getProperty("targetHz")));
            }
        }
    }

    if (const auto name = obj->getProperty("instrumentName").toString().trim(); name.isNotEmpty())
        config.instrumentName = name.toStdString();

    if (const auto scale = numberFromVar(obj->getProperty("scaleLengthMm")))
        config.scaleLengthMm = std::clamp(*scale, 450.0, 900.0);

    if (const auto label = firstProperty(*obj, { "pickupLabel", "pickupPositionLabel" }).toString().trim(); label.isNotEmpty())
        config.pickupLabel = label.toStdString();

    if (const auto plucks = numberFromVar(obj->getProperty("plucksPerString")))
        options.plucksPerString = detail::clampInt(*plucks, 1, 3);

    if (const auto fret12 = boolFromVar(firstProperty(*obj, { "enableFret12Pass", "includeFret12Pass" })))
        options.enableFret12Pass = *fret12;

    options.plucksPerString = std::clamp(options.plucksPerString, 1, 3);
    config.plucksPerString = options.plucksPerString;
    config.includeFret12Pass = options.enableFret12Pass;
    return { config, options };
}

/// Config that reproduces the session tuning/instrument of `profile` with host options applied.
inline core::CalibrationConfig configForProfile(const core::GuitarProfile& profile, const CalibrationOptions& options)
{
    core::CalibrationConfig config {};
    config.tuning = tuningFromProfile(profile);
    config.instrumentName = profile.instrument.name;
    config.scaleLengthMm = profile.instrument.scaleLengthMm;
    config.pickupLabel = profile.instrument.pickupPositionLabel;
    config.plucksPerString = std::clamp(options.plucksPerString, 1, 3);
    config.includeFret12Pass = options.enableFret12Pass;
    return config;
}

/// Applies host options to the session, then loads `profile` (if any). CalibrationSession::
/// loadProfile() keeps the configured pluck count / 12th-fret pass, so configure must come first.
inline void restoreSession(core::CalibrationSession& session,
                           const CalibrationOptions& options,
                           const core::GuitarProfile* profile)
{
    if (profile != nullptr) {
        session.configure(configForProfile(*profile, options));
        session.loadProfile(*profile);
    } else {
        core::CalibrationConfig config {};
        config.plucksPerString = std::clamp(options.plucksPerString, 1, 3);
        config.includeFret12Pass = options.enableFret12Pass;
        session.configure(config);
    }
}

//==============================================================================================
// CalibrationBridge — native-function registration + event payloads
//==============================================================================================
class CalibrationBridge {
public:
    /// onStateChanged: the owner re-emits its "state" event (calibrated flag / profile name).
    CalibrationBridge(CalibrationHost& host, std::function<void()> onStateChanged)
        : host_(host), onStateChanged_(std::move(onStateChanged))
    {
        const auto snapshot = host_.calibrationSession().getSnapshot();
        observe(snapshot);
        lastCalibrated_ = snapshot.profile.isFullyCalibrated();
        lastProfileName_ = toJuceString(snapshot.profile.instrument.name);
    }

    CalibrationBridge(const CalibrationBridge&) = delete;
    CalibrationBridge& operator=(const CalibrationBridge&) = delete;

    /// CalibrationState payload; savedProfiles requires a profiles-folder scan (file I/O).
    [[nodiscard]] juce::var createStatePayload(bool includeSavedProfiles)
    {
        const auto snapshot = host_.calibrationSession().getSnapshot();
        observe(snapshot);

        juce::Array<juce::var> savedProfiles;
        SnapshotContext context;
        context.options = host_.getCalibrationOptions();
        context.activeProfileId = host_.getActiveProfileId();
        context.lastPartialsStringNumber = lastPartialsStringNumber_;
        if (includeSavedProfiles) {
            savedProfiles = profiles::listProfiles();
            context.savedProfiles = &savedProfiles;
        }
        return serializeCalibrationSnapshot(snapshot, context);
    }

    /// "calibration" event payload for the owners' 30 Hz timer.
    [[nodiscard]] juce::var createEventPayload() { return createStatePayload(false); }

    /// True when the calibrated flag or profile name changed since the last call (the owner then
    /// re-emits "state" so the top bar's profile badge stays in sync).
    [[nodiscard]] bool consumeSummaryChange()
    {
        const auto snapshot = host_.calibrationSession().getSnapshot();
        const bool calibrated = snapshot.profile.isFullyCalibrated();
        const auto name = toJuceString(snapshot.profile.instrument.name);
        if (calibrated == lastCalibrated_ && name == lastProfileName_)
            return false;

        lastCalibrated_ = calibrated;
        lastProfileName_ = name;
        return true;
    }

    /// Saves the session profile. Re-saving the active saved profile under its own name updates
    /// that file in place; any other save (new calibration, new name, other tuning/pickup) gets a
    /// fresh unique id, so an existing profile is never silently overwritten.
    juce::var saveProfile(const juce::String& requestedName)
    {
        auto& session = host_.calibrationSession();
        const auto snapshot = session.getSnapshot();
        auto profile = snapshot.profile;

        const auto currentName = toJuceString(profile.instrument.name).trim();
        auto name = requestedName.trim();
        if (name.isEmpty())
            name = currentName;
        if (name.isEmpty())
            name = "Guitar Profile";

        const auto activeId = host_.getActiveProfileId();
        const bool updateInPlace = activeId.isNotEmpty() && name == currentName && profiles::profileExists(activeId);

        juce::String profileId;
        if (updateInPlace) {
            profileId = profiles::sanitiseProfileId(activeId);
        } else {
            const auto tuningLabel = tuningFromProfile(profile).isCustom()
                                         ? juce::String { "custom" }
                                         : toJuceString(profile.instrument.tuningPresetId);
            profileId = profiles::makeUniqueProfileId(
                profiles::makeProfileIdBase(name, tuningLabel, toJuceString(profile.instrument.pickupPositionLabel)));
            profile.createdUtc = currentUtcIso8601();
        }

        profile.instrument.name = name.toStdString();
        profile.profileId = profileId.toStdString();
        if (profile.createdUtc.empty())
            profile.createdUtc = currentUtcIso8601();

        const auto error = profiles::saveProfile(profile);
        const bool ok = error.isEmpty();
        if (ok) {
            // loadProfile() adopts the new name/id but resets capture state, so never interrupt a
            // running guided session; the file is saved either way.
            if (!snapshot.active)
                session.loadProfile(profile);
            host_.setActiveProfileId(profileId);
        }

        notifyStateChanged();
        return makeProfileResult(ok, error, ok ? profileId : juce::String {});
    }

    juce::var loadProfile(const juce::String& requestedId)
    {
        juce::String error;
        const auto loaded = profiles::loadProfile(requestedId, &error);
        juce::String loadedId;
        if (loaded.has_value()) {
            restoreSession(host_.calibrationSession(), host_.getCalibrationOptions(), &*loaded);
            loadedId = profiles::sanitiseProfileId(requestedId);
            host_.setActiveProfileId(loadedId);
            error.clear();
        }

        notifyStateChanged();
        return makeProfileResult(loaded.has_value(), error, loadedId);
    }

    juce::var configure(const juce::var& configVar)
    {
        auto& session = host_.calibrationSession();
        auto [config, options] = parseCalibrationConfig(configVar, session.getSnapshot(), host_.getCalibrationOptions());
        host_.setCalibrationOptions(options);
        session.configure(config);
        // configure() replaces the profile with an uncalibrated one for the new tuning; it is no
        // longer the saved profile.
        host_.setActiveProfileId({});
        notifyStateChanged();
        return createStatePayload(true);
    }

#if JUCE_WEB_BROWSER_RESOURCE_PROVIDER_AVAILABLE
    /// Registers every calibration native function. The bridge must outlive the browser.
    [[nodiscard]] juce::WebBrowserComponent::Options addNativeFunctions(juce::WebBrowserComponent::Options options)
    {
        using Args = juce::Array<juce::var>;
        using Completion = juce::WebBrowserComponent::NativeFunctionCompletion;

        auto sessionCall = [this](auto&& action, bool stateChanged) {
            return [this, action, stateChanged](const Args& args, Completion completion) {
                action(host_.calibrationSession(), args);
                if (stateChanged)
                    notifyStateChanged();
                completion(createStatePayload(true));
            };
        };

        return options
            .withNativeFunction("getCalibrationState",
                                [this](const Args&, Completion completion) { completion(createStatePayload(true)); })
            .withNativeFunction("configureCalibration",
                                [this](const Args& args, Completion completion) {
                                    completion(configure(args.size() > 0 ? args[0] : juce::var {}));
                                })
            .withNativeFunction("startCalibration",
                                [this](const Args&, Completion completion) {
                                    if (!host_.canStartCalibration()) {
                                        auto response = createStatePayload(true);
                                        response.getDynamicObject()->setProperty("statusMessage",
                                            "Stop recording or playback before calibrating.");
                                        completion(response);
                                        return;
                                    }
                                    host_.calibrationSession().startSession();
                                    notifyStateChanged();
                                    completion(createStatePayload(true));
                                })
            .withNativeFunction("cancelCalibration",
                                sessionCall([](core::CalibrationSession& s, const Args&) { s.cancelSession(); }, true))
            .withNativeFunction("skipNoiseFloor",
                                sessionCall([](core::CalibrationSession& s, const Args&) { s.skipNoiseFloor(); }, false))
            .withNativeFunction("selectCalibrationString",
                                sessionCall(
                                    [](core::CalibrationSession& s, const Args& args) {
                                        if (args.size() > 0) {
                                            if (const auto n = numberFromVar(args[0]))
                                                s.selectString(static_cast<std::uint8_t>(detail::clampInt(*n, 1, 7)));
                                        }
                                    },
                                    false))
            .withNativeFunction("retryCalibrationString",
                                sessionCall([](core::CalibrationSession& s, const Args&) { s.retryActiveString(); }, false))
            .withNativeFunction("saveCalibrationProfile",
                                [this](const Args& args, Completion completion) {
                                    completion(saveProfile(args.size() > 0 ? args[0].toString() : juce::String {}));
                                })
            .withNativeFunction("loadCalibrationProfile",
                                [this](const Args& args, Completion completion) {
                                    completion(loadProfile(args.size() > 0 ? args[0].toString() : juce::String {}));
                                })
            .withNativeFunction("listCalibrationProfiles",
                                [](const Args&, Completion completion) { completion(profiles::listProfiles()); });
    }
#endif

private:
    /// Attributes lastPartials to the string that was active when they were captured: a pluck
    /// that completes a string advances activeStringNumber in the same session update that
    /// publishes its partials, so the string observed on the previous poll is the captured one.
    void observe(const core::CalibrationSnapshot& snapshot)
    {
        const auto signature = detail::partialsSignature(snapshot.lastPartials);
        if (signature != lastPartialsSignature_) {
            lastPartialsSignature_ = signature;
            if (snapshot.lastPartials.empty())
                lastPartialsStringNumber_ = 0;
            else
                lastPartialsStringNumber_ = previousActiveString_ > 0 ? previousActiveString_
                                                                      : static_cast<int>(snapshot.activeStringNumber);
        }
        previousActiveString_ = static_cast<int>(snapshot.activeStringNumber);
    }

    void notifyStateChanged()
    {
        const auto snapshot = host_.calibrationSession().getSnapshot();
        lastCalibrated_ = snapshot.profile.isFullyCalibrated();
        lastProfileName_ = toJuceString(snapshot.profile.instrument.name);
        if (onStateChanged_)
            onStateChanged_();
    }

    juce::var makeProfileResult(bool ok, const juce::String& error, const juce::String& profileId)
    {
        const auto savedProfiles = profiles::listProfiles();
        juce::DynamicObject::Ptr res { new juce::DynamicObject() };
        res->setProperty("ok", ok);
        res->setProperty("error", error);
        res->setProperty("profileId", profileId);
        res->setProperty("savedProfiles", savedProfiles);
        res->setProperty("calibration", createStatePayload(true));
        return juce::var { res.get() };
    }

    CalibrationHost& host_;
    std::function<void()> onStateChanged_;

    std::uint64_t lastPartialsSignature_ = 0;
    int lastPartialsStringNumber_ = 0;
    int previousActiveString_ = 0;
    bool lastCalibrated_ = false;
    juce::String lastProfileName_;
};

} // namespace choralim::shell
