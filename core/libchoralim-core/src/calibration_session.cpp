// SPDX-License-Identifier: Apache-2.0
#include "choralim/core/calibration_session.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace choralim::core {

namespace {

constexpr double kNoiseFloorDurationSec = 2.0;
constexpr double kPluckCaptureDurationSec = 0.75;
constexpr double kOnsetAboveNoiseDb = 13.0;
constexpr double kOnsetMinLevelDb = -50.0;
constexpr double kRearmQuietMarginDb = 4.0;
constexpr double kFluxJumpDb = 6.5;
constexpr double kQuietRearmDurationSec = 0.020;    // > 1 period of A1 (18.2 ms)
constexpr double kRefractoryFluxDurationSec = 0.095; // ~95 ms post-capture guard
constexpr double kFluxHoldSec = 0.045;              // >= 2.5 periods of A1 (55 Hz)
constexpr double kFluxRampGuardSec = 0.020;         // acoustic attack ramp window
constexpr double kPreRollDurationSec = 0.015;       // preserve full acoustic attack
constexpr double kClipLimitDbfs = -0.5;
constexpr double kOutOfTuneThresholdCents = 45.0;
constexpr double kWrongStringMatchCents = 45.0;
constexpr double kWrongNoteThresholdCents = 150.0;
constexpr double kHighNoiseFloorDbfs = -48.0;
constexpr double kLowLevelMinDbfs = -64.0;
constexpr double kLowLevelAboveNoiseDb = 6.0;
constexpr double kLowLevelTriggerSec = 0.12;
constexpr double kLowLevelHoldSec = 0.60;
constexpr double kWrongPitchTriggerSec = 0.08;
constexpr double kRingingHintTriggerSec = 0.20;
constexpr double kNoiseBlockHintTriggerSec = 0.35;
constexpr double kClippingHoldSec = 0.80;

double computeBlockPeakDb(std::span<const float> block) noexcept
{
    double peak = 0.0;
    for (float s : block)
        peak = std::max(peak, std::abs(static_cast<double>(s)));
    if (peak <= 1.0e-6)
        return -120.0;
    return std::max(-120.0, 20.0 * std::log10(peak));
}

std::size_t prevPowerOfTwo(std::size_t n) noexcept
{
    if (n == 0)
        return 0;
    std::size_t p = 1;
    while ((p << 1) <= n)
        p <<= 1;
    return p;
}

double computeMedian(std::vector<double> values)
{
    if (values.empty())
        return 0.0;
    const std::size_t mid = values.size() / 2;
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(mid), values.end());
    double med = values[mid];
    if ((values.size() & 1U) == 0U) {
        const auto maxLower = std::max_element(
            values.begin(), values.begin() + static_cast<std::ptrdiff_t>(mid));
        med = 0.5 * (med + *maxLower);
    }
    return med;
}

double computeBlockRmsDb(std::span<const float> block) noexcept
{
    if (block.empty())
        return -120.0;
    double sumSq = 0.0;
    for (float s : block) {
        const double v = static_cast<double>(s);
        sumSq += v * v;
    }
    const double rms = std::sqrt(sumSq / static_cast<double>(block.size()));
    if (rms <= 1.0e-6)
        return -120.0;
    return std::max(-120.0, 20.0 * std::log10(rms));
}

std::string formatRejectionMessage(const std::string& reason)
{
    if (reason == "clipping")
        return "Input clipped — lower input trim or pluck slightly softer and try again.";
    if (reason == "too_quiet")
        return "Pluck too quiet — strike clearly and let the string ring.";
    if (reason == "out_of_tune")
        return "String out of tune (>45 cents off target) — tune using the live strobe tuner.";
    if (reason == "low_clarity")
        return "Unclear pitch — mute other strings and pluck cleanly.";
    if (reason == "insufficient_partials")
        return "Insufficient harmonics detected — strike cleanly with pick and let ring.";
    return "Pluck rejected — please try again.";
}

} // namespace

CalibrationSession::CalibrationSession()
    : pitchTracker_(48000.0, 440.0)
    , tunerRing_(kTunerWindowSize, 0.0f)
    , tunerWork_(kTunerWindowSize, 0.0f)
{
    config_.plucksPerString = 2;
    profile_ = makeDefaultGuitarProfile(
        config_.tuning, config_.instrumentName, config_.scaleLengthMm, config_.pickupLabel);
    profile_.inputEnvironment.sampleRateHz = sampleRate_;
    activeStringNumber_ = config_.tuning.stringCount();
    statusMessage_ = "Ready to calibrate.";
}

void CalibrationSession::configure(const CalibrationConfig& config)
{
    std::lock_guard<std::mutex> lock(mutex_);
    config_ = config;
    config_.plucksPerString = std::clamp(config_.plucksPerString, 1, 3);
    if (config_.instrumentName.empty())
        config_.instrumentName = "Electric Guitar";
    if (config_.pickupLabel.empty())
        config_.pickupLabel = "Bridge";
    if (!std::isfinite(config_.scaleLengthMm) || config_.scaleLengthMm <= 100.0)
        config_.scaleLengthMm = 635.0;

    pitchTracker_.prepare(sampleRate_, config_.tuning.referenceA4Hz());

    profile_ = makeDefaultGuitarProfile(
        config_.tuning, config_.instrumentName, config_.scaleLengthMm, config_.pickupLabel);
    profile_.inputEnvironment.sampleRateHz = sampleRate_;

    phase_ = CalibrationPhase::Idle;
    active_ = false;
    noiseFloorMeasured_ = false;
    noiseFloorProgress_ = 0.0;
    captureProgress_ = 0.0;
    activeStringNumber_ = config_.tuning.stringCount();
    lastRejectionReason_.clear();
    lastPartials_.clear();
    noiseBuffer_.clear();
    acceptedOpenTakes_.clear();
    acceptedFret12Takes_.clear();
    hasStringPickupRatio_.fill(false);
    openDoneThisSession_.fill(false);
    fret12Done_.fill(false);
    resetCaptureStateLocked(CaptureState::Armed);
    resetWaitingHintsLocked(true);
    refreshLiveTunerOffsetLocked();
    updateStatusMessageLocked();
}

void CalibrationSession::startSession()
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& s : profile_.strings)
        s.calibrated = false;

    phase_ = CalibrationPhase::NoiseFloor;
    active_ = true;
    noiseFloorMeasured_ = false;
    noiseFloorProgress_ = 0.0;
    captureProgress_ = 0.0;
    activeStringNumber_ = config_.tuning.stringCount();
    lastRejectionReason_.clear();
    lastPartials_.clear();
    noiseBuffer_.clear();
    noiseBuffer_.reserve(static_cast<std::size_t>(std::round(kNoiseFloorDurationSec * sampleRate_)) + 256);
    acceptedOpenTakes_.clear();
    acceptedFret12Takes_.clear();
    hasStringPickupRatio_.fill(false);
    openDoneThisSession_.fill(false);
    fret12Done_.fill(false);
    resetCaptureStateLocked(CaptureState::Armed);
    resetWaitingHintsLocked(true);
    refreshLiveTunerOffsetLocked();
    updateStatusMessageLocked();
}

void CalibrationSession::cancelSession()
{
    std::lock_guard<std::mutex> lock(mutex_);
    phase_ = CalibrationPhase::Idle;
    active_ = false;
    captureProgress_ = 0.0;
    noiseBuffer_.clear();
    acceptedOpenTakes_.clear();
    acceptedFret12Takes_.clear();
    resetCaptureStateLocked(CaptureState::Armed);
    resetWaitingHintsLocked(true);
    refreshLiveTunerOffsetLocked();
    statusMessage_ = "Calibration cancelled.";
}

void CalibrationSession::skipNoiseFloor()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (phase_ != CalibrationPhase::NoiseFloor)
        return;

    const std::size_t minUsefulNoiseSamples =
        static_cast<std::size_t>(std::round(0.25 * sampleRate_));
    if (noiseBuffer_.size() >= minUsefulNoiseSamples) {
        const NoiseFloorAnalysis nf = CalibrationAnalyzer::analyzeNoiseFloor(noiseBuffer_, sampleRate_);
        profile_.inputEnvironment.sampleRateHz = sampleRate_;
        profile_.inputEnvironment.noiseFloorDbfs = nf.noiseFloorDbfs;
        profile_.inputEnvironment.mainsHumHz = nf.mainsHumHz;
        profile_.inputEnvironment.mainsHumDbfs = nf.mainsHumDbfs;
        noiseFloorMeasured_ = true;
    }

    noiseBuffer_.clear();
    noiseFloorProgress_ = 1.0;
    phase_ = CalibrationPhase::OpenPluck;
    active_ = true;
    activeStringNumber_ = config_.tuning.stringCount();
    captureProgress_ = 0.0;
    lastRejectionReason_.clear();
    acceptedOpenTakes_.clear();
    acceptedFret12Takes_.clear();
    resetCaptureStateLocked(CaptureState::Armed);
    resetWaitingHintsLocked(true);
    refreshLiveTunerOffsetLocked();
    updateStatusMessageLocked();
}

void CalibrationSession::selectString(std::uint8_t stringNumber)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (stringNumber < 1 || stringNumber > config_.tuning.stringCount())
        return;

    activeStringNumber_ = stringNumber;
    if (phase_ == CalibrationPhase::Idle ||
        phase_ == CalibrationPhase::Completed ||
        phase_ == CalibrationPhase::NoiseFloor) {
        phase_ = CalibrationPhase::OpenPluck;
        active_ = true;
        noiseBuffer_.clear();
    }

    if (phase_ == CalibrationPhase::OpenPluck) {
        acceptedOpenTakes_.clear();
        if (StringCalibrationProfile* sp = profile_.findString(stringNumber))
            sp->calibrated = false;
    } else if (phase_ == CalibrationPhase::Fret12Pluck) {
        acceptedFret12Takes_.clear();
        fret12Done_[stringNumber] = false;
    }

    captureProgress_ = 0.0;
    lastRejectionReason_.clear();
    resetCaptureStateLocked(CaptureState::Armed);
    resetWaitingHintsLocked(true);
    refreshLiveTunerOffsetLocked();
    updateStatusMessageLocked();
}

void CalibrationSession::retryActiveString()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (phase_ == CalibrationPhase::Completed) {
        phase_ = config_.includeFret12Pass ? CalibrationPhase::Fret12Pluck : CalibrationPhase::OpenPluck;
        active_ = true;
    } else if (phase_ == CalibrationPhase::Idle) {
        phase_ = CalibrationPhase::OpenPluck;
        active_ = true;
    }

    if (phase_ == CalibrationPhase::OpenPluck) {
        acceptedOpenTakes_.clear();
        if (StringCalibrationProfile* sp = profile_.findString(activeStringNumber_))
            sp->calibrated = false;
    } else if (phase_ == CalibrationPhase::Fret12Pluck) {
        acceptedFret12Takes_.clear();
        if (activeStringNumber_ < fret12Done_.size())
            fret12Done_[activeStringNumber_] = false;
    } else if (phase_ == CalibrationPhase::NoiseFloor) {
        noiseBuffer_.clear();
        noiseFloorProgress_ = 0.0;
        noiseFloorMeasured_ = false;
    }

    captureProgress_ = 0.0;
    lastRejectionReason_.clear();
    resetCaptureStateLocked(CaptureState::Armed);
    resetWaitingHintsLocked(true);
    refreshLiveTunerOffsetLocked();
    updateStatusMessageLocked();
}

bool CalibrationSession::loadProfile(const GuitarProfile& profile, std::string* errorOut)
{
    std::string validationError;
    if (!validateGuitarProfile(profile, &validationError)) {
        if (errorOut != nullptr)
            *errorOut = validationError;
        std::lock_guard<std::mutex> lock(mutex_);
        statusMessage_ = "Profile rejected: " + validationError;
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    profile_ = profile;

    Tuning tuning = Tuning::fromPreset(
        profile.instrument.tuningPresetId, profile.instrument.referenceA4Hz);
    if (tuning.stringCount() != profile.instrument.stringCount) {
        const std::string_view fallbackPreset =
            (profile.instrument.stringCount == 7) ? "b-standard-7" : "e-standard";
        tuning = Tuning::fromPreset(fallbackPreset, profile.instrument.referenceA4Hz);
    }
    for (const auto& sp : profile.strings) {
        tuning.setStringMidi(sp.stringIndex, sp.midiNote);
        // Preserve exact (non-12-TET) per-string targets.
        const double tetHz = Tuning::midiToHz(static_cast<double>(sp.midiNote), tuning.referenceA4Hz());
        if (std::abs(1200.0 * std::log2(sp.targetHz / tetHz)) > 0.01)
            tuning.setStringHz(sp.stringIndex, sp.targetHz);
    }

    config_.tuning = tuning;
    config_.instrumentName = profile.instrument.name;
    config_.scaleLengthMm = profile.instrument.scaleLengthMm;
    config_.pickupLabel = profile.instrument.pickupPositionLabel;

    pitchTracker_.setReferenceA4Hz(tuning.referenceA4Hz());

    if (profile.inputEnvironment.sampleRateHz >= 8000.0 &&
        std::isfinite(profile.inputEnvironment.sampleRateHz)) {
        applySampleRateLocked(profile.inputEnvironment.sampleRateHz);
    }

    activeStringNumber_ = config_.tuning.stringCount();
    phase_ = profile_.isFullyCalibrated() ? CalibrationPhase::Completed : CalibrationPhase::Idle;
    active_ = false;
    noiseFloorMeasured_ = profile_.isFullyCalibrated();
    noiseFloorProgress_ = profile_.isFullyCalibrated() ? 1.0 : 0.0;
    captureProgress_ = 0.0;
    lastRejectionReason_.clear();
    noiseBuffer_.clear();
    acceptedOpenTakes_.clear();
    acceptedFret12Takes_.clear();
    hasStringPickupRatio_.fill(false);
    openDoneThisSession_.fill(false);
    fret12Done_.fill(false);
    resetCaptureStateLocked(CaptureState::Armed);
    resetWaitingHintsLocked(true);
    refreshLiveTunerOffsetLocked();
    updateStatusMessageLocked();
    return true;
}

void CalibrationSession::setSampleRate(double sampleRate)
{
    std::lock_guard<std::mutex> lock(mutex_);
    applySampleRateLocked(sampleRate);
}

void CalibrationSession::processSamples(std::span<const float> monoSamples, double sampleRate)
{
    std::lock_guard<std::mutex> lock(mutex_);

    if (std::isfinite(sampleRate) && sampleRate >= 8000.0 && std::abs(sampleRate - sampleRate_) > 0.5)
        applySampleRateLocked(sampleRate);

    if (monoSamples.empty())
        return;

    std::size_t offset = 0;
    while (offset < monoSamples.size()) {
        const std::size_t chunkLen = std::min(kAnalysisHopSize, monoSamples.size() - offset);
        const std::span<const float> chunk = monoSamples.subspan(offset, chunkLen);
        offset += chunkLen;

        // 1. Always keep the live strobe tuner active regardless of phase.
        pushTunerSamplesLocked(chunk);

        // 2. Phase-specific processing.
        if (phase_ == CalibrationPhase::NoiseFloor) {
            const std::size_t targetSamples =
                static_cast<std::size_t>(std::round(kNoiseFloorDurationSec * sampleRate_));
            const std::size_t needed =
                (targetSamples > noiseBuffer_.size()) ? (targetSamples - noiseBuffer_.size()) : 0;
            const std::size_t toTake = std::min(needed, chunk.size());

            noiseBuffer_.insert(
                noiseBuffer_.end(),
                chunk.begin(),
                chunk.begin() + static_cast<std::ptrdiff_t>(toTake));

            noiseFloorProgress_ = (targetSamples > 0)
                ? std::clamp(
                    static_cast<double>(noiseBuffer_.size()) / static_cast<double>(targetSamples),
                    0.0,
                    1.0)
                : 1.0;

            if (noiseBuffer_.size() >= targetSamples) {
                const NoiseFloorAnalysis nf =
                    CalibrationAnalyzer::analyzeNoiseFloor(noiseBuffer_, sampleRate_);
                profile_.inputEnvironment.sampleRateHz = sampleRate_;
                profile_.inputEnvironment.noiseFloorDbfs = nf.noiseFloorDbfs;
                profile_.inputEnvironment.mainsHumHz = nf.mainsHumHz;
                profile_.inputEnvironment.mainsHumDbfs = nf.mainsHumDbfs;
                noiseFloorMeasured_ = true;

                noiseBuffer_.clear();
                noiseFloorProgress_ = 1.0;
                phase_ = CalibrationPhase::OpenPluck;
                active_ = true;
                activeStringNumber_ = config_.tuning.stringCount();
                captureProgress_ = 0.0;
                lastRejectionReason_.clear();
                resetCaptureStateLocked(CaptureState::Armed);
                resetWaitingHintsLocked(true);
                refreshLiveTunerOffsetLocked();
                updateStatusMessageLocked();

                // Forward any remaining samples in this chunk to OpenPluck.
                if (toTake < chunk.size())
                    handlePluckSampleBlockLocked(chunk.subspan(toTake));
            } else {
                updateNoiseFloorHintLocked(computeBlockRmsDb(chunk), computeBlockPeakDb(chunk));
            }
        } else if (phase_ == CalibrationPhase::OpenPluck || phase_ == CalibrationPhase::Fret12Pluck) {
            handlePluckSampleBlockLocked(chunk);
        } else {
            // Idle / Completed: capture hints never apply outside active calibration.
            captureHint_.clear();
        }
    }
}

CalibrationSnapshot CalibrationSession::getSnapshot() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    CalibrationSnapshot snap;
    snap.phase = phase_;
    snap.active = active_;
    snap.noiseFloorProgress = noiseFloorProgress_;
    snap.captureProgress = captureProgress_;
    snap.activeStringNumber = activeStringNumber_;
    snap.plucksCompletedForString = (phase_ == CalibrationPhase::Fret12Pluck)
        ? static_cast<int>(acceptedFret12Takes_.size())
        : static_cast<int>(acceptedOpenTakes_.size());
    snap.plucksRequiredForString = config_.plucksPerString;
    snap.statusMessage = statusMessage_;
    snap.lastRejectionReason = lastRejectionReason_;
    snap.captureHint = captureHint_;
    snap.liveTuner = liveTuner_;
    snap.lastPartials = lastPartials_;
    snap.profile = profile_;
    return snap;
}

// -----------------------------------------------------------------------------
// Private helpers (caller holds mutex_)
// -----------------------------------------------------------------------------

void CalibrationSession::applySampleRateLocked(double sampleRate)
{
    if (!std::isfinite(sampleRate) || sampleRate < 8000.0 || sampleRate > 384000.0)
        return;

    sampleRate_ = sampleRate;
    fluxRampGuardBlocks_ = std::clamp<std::size_t>(
        static_cast<std::size_t>(std::ceil(kFluxRampGuardSec * sampleRate_ / static_cast<double>(kAnalysisHopSize))),
        1,
        kMaxFluxHistoryBlocks / 3);
    fluxBaselineBlocks_ = std::clamp<std::size_t>(
        static_cast<std::size_t>(std::ceil(kFluxHoldSec * sampleRate_ / static_cast<double>(kAnalysisHopSize))),
        2,
        kMaxFluxHistoryBlocks - fluxRampGuardBlocks_);
    fluxTotalBlocks_ = std::min<std::size_t>(kMaxFluxHistoryBlocks, fluxBaselineBlocks_ + fluxRampGuardBlocks_);
    fluxHistoryCount_ = 0;
    fluxHistoryPos_ = 0;

    quietRearmRequiredBlocks_ = std::max<int>(
        2,
        static_cast<int>(std::ceil(kQuietRearmDurationSec * sampleRate_ / static_cast<double>(kAnalysisHopSize))));
    refractoryFluxBlocks_ = std::max<int>(
        4,
        static_cast<int>(std::ceil(kRefractoryFluxDurationSec * sampleRate_ / static_cast<double>(kAnalysisHopSize))));

    const auto hopMultiplier = static_cast<std::size_t>(
        std::max(1.0, std::round(sampleRate_ / 48000.0)));
    tunerHopSize_ = kAnalysisHopSize * hopMultiplier;

    pitchTracker_.prepare(sampleRate_, config_.tuning.referenceA4Hz());
    profile_.inputEnvironment.sampleRateHz = sampleRate_;

    std::fill(tunerRing_.begin(), tunerRing_.end(), 0.0f);
    tunerWritePos_ = 0;
    tunerFilled_ = 0;
    tunerHopCounter_ = 0;
    liveTuner_ = PitchEstimate{};

    noiseBuffer_.clear();
    if (phase_ == CalibrationPhase::NoiseFloor)
        noiseFloorProgress_ = 0.0;
    resetCaptureStateLocked(CaptureState::Armed);
    resetWaitingHintsLocked(true);
}

void CalibrationSession::resetCaptureStateLocked(CaptureState nextState)
{
    captureState_ = nextState;
    onsetAccumCount_ = 0;
    preRollRing_.fill(0.0f);
    preRollWritePos_ = 0;
    preRollFilled_ = 0;
    quietRearmBlocks_ = 0;
    refractoryBlocks_ = 0;
    pluckBuffer_.clear();
    captureProgress_ = 0.0;
}

void CalibrationSession::resetWaitingHintsLocked(bool clearHintText) noexcept
{
    postRejectionHintActive_ = false;
    waitingRingSec_ = 0.0;
    waitingUnpitchedNoiseSec_ = 0.0;
    lowLevelSec_ = 0.0;
    lowLevelHoldSec_ = 0.0;
    wrongPitchSec_ = 0.0;
    clippingHoldSec_ = 0.0;
    if (clearHintText)
        captureHint_.clear();
}

void CalibrationSession::refreshLiveTunerOffsetLocked() noexcept
{
    if (!liveTuner_.valid || !std::isfinite(liveTuner_.frequencyHz) || liveTuner_.frequencyHz <= 0.0)
        return;

    liveTuner_.midiNote = Tuning::hzToMidi(liveTuner_.frequencyHz, config_.tuning.referenceA4Hz());
    const double targetF0 = currentTargetF0Locked();
    if (targetF0 > 0.0 && std::isfinite(targetF0)) {
        liveTuner_.centsOffset = 1200.0 * std::log2(liveTuner_.frequencyHz / targetF0);
    } else {
        const double nearestMidi = std::round(liveTuner_.midiNote);
        liveTuner_.centsOffset = (liveTuner_.midiNote - nearestMidi) * 100.0;
    }
}

std::string CalibrationSession::activeTargetLabelLocked() const
{
    const StringSpec spec = config_.tuning.stringSpec(activeStringNumber_);
    if (phase_ == CalibrationPhase::Fret12Pluck) {
        const auto fret12Midi = static_cast<std::uint8_t>(std::min<int>(127, static_cast<int>(spec.midiNote) + 12));
        return midiNoteToLabel(fret12Midi) + " (Fret 12)";
    }
    return midiNoteToLabel(spec.midiNote);
}

std::string CalibrationSession::formatWrongPitchHintLocked(double heardHz, double targetF0Hz) const
{
    const std::string activeStr = std::to_string(activeStringNumber_);
    if (!std::isfinite(heardHz) || heardHz <= 0.0 || !std::isfinite(targetF0Hz) || targetF0Hz <= 0.0)
        return "Out of tune. Tune with the live tuner, then pluck string " + activeStr + " again.";

    const double cents = 1200.0 * std::log2(heardHz / targetF0Hz);
    const std::string targetLabel = activeTargetLabelLocked();

    // Special case during Fret-12 pass: player plucked the active string open.
    if (phase_ == CalibrationPhase::Fret12Pluck) {
        const double openHz = config_.tuning.stringSpec(activeStringNumber_).targetHz;
        if (openHz > 0.0 && std::abs(1200.0 * std::log2(heardHz / openHz)) <= kWrongStringMatchCents) {
            return "Heard open string " + activeStr + ". Hold fret 12 on string " + activeStr +
                " and pluck again.";
        }
    }

    // Check if the detected pitch closely matches another string in the tuning.
    std::uint8_t matchedString = 0;
    double bestOtherCents = kWrongStringMatchCents + 1.0;
    bool matchedFret12 = false;
    for (std::uint8_t s = 1; s <= config_.tuning.stringCount(); ++s) {
        if (s == activeStringNumber_)
            continue;
        const StringSpec other = config_.tuning.stringSpec(s);
        if (other.targetHz <= 0.0)
            continue;
        const double openErr = std::abs(1200.0 * std::log2(heardHz / other.targetHz));
        if (openErr <= kWrongStringMatchCents && openErr < bestOtherCents) {
            bestOtherCents = openErr;
            matchedString = s;
            matchedFret12 = false;
        }
        if (phase_ == CalibrationPhase::Fret12Pluck) {
            const double f12Err = std::abs(1200.0 * std::log2(heardHz / (2.0 * other.targetHz)));
            if (f12Err <= kWrongStringMatchCents && f12Err < bestOtherCents) {
                bestOtherCents = f12Err;
                matchedString = s;
                matchedFret12 = true;
            }
        }
    }

    if (matchedString >= 1) {
        const StringSpec other = config_.tuning.stringSpec(matchedString);
        const auto otherMidi = matchedFret12
            ? static_cast<std::uint8_t>(std::min<int>(127, static_cast<int>(other.midiNote) + 12))
            : other.midiNote;
        const std::string otherLabel = midiNoteToLabel(otherMidi);
        return "Heard string " + std::to_string(matchedString) + " (" + otherLabel +
            "). Mute, then pluck string " + activeStr + " (" + targetLabel + ").";
    }

    if (std::abs(cents) > kWrongNoteThresholdCents) {
        const double heardMidiF = Tuning::hzToMidi(heardHz, config_.tuning.referenceA4Hz());
        const auto heardMidi = static_cast<std::uint8_t>(
            std::clamp<long long>(std::llround(heardMidiF), 0, 127));
        const std::string heardLabel = midiNoteToLabel(heardMidi);
        return "Heard " + heardLabel + " instead of " + targetLabel +
            ". Mute, then pluck string " + activeStr + ".";
    }

    const long long absCents = std::llround(std::abs(cents));
    if (cents > 0.0) {
        return "String " + activeStr + " is sharp (+" + std::to_string(absCents) +
            " cents). Tune down toward " + targetLabel + ".";
    }
    return "String " + activeStr + " is flat (-" + std::to_string(absCents) +
        " cents). Tune up toward " + targetLabel + ".";
}

void CalibrationSession::updateNoiseFloorHintLocked(double blockRmsDb, double blockPeakDb)
{
    const double effectiveRmsDb = std::max(blockRmsDb, static_cast<double>(liveTuner_.rmsDb));
    if (blockPeakDb >= kClipLimitDbfs) {
        captureHint_ = "Input clipping. Lower your mic or interface gain.";
    } else if (liveTuner_.valid && liveTuner_.rmsDb > -48.0f) {
        captureHint_ = "String ringing. Mute all strings during the noise check.";
    } else if (effectiveRmsDb > -42.0) {
        captureHint_ = "Too much background noise. Move to a quieter spot or lower mic gain.";
    } else {
        captureHint_.clear();
    }
}

void CalibrationSession::updateWaitingHintLocked(
    double blockRmsDb,
    double blockPeakDb,
    double onsetThresholdDb)
{
    const double dt = static_cast<double>(kAnalysisHopSize) / sampleRate_;
    const double rearmThresholdDb = onsetThresholdDb - kRearmQuietMarginDb;
    const double targetF0 = currentTargetF0Locked();
    const double noiseFloorDb = static_cast<double>(profile_.inputEnvironment.noiseFloorDbfs);
    const std::string activeStr = std::to_string(activeStringNumber_);

    if (blockPeakDb >= kClipLimitDbfs)
        clippingHoldSec_ = kClippingHoldSec;
    else
        clippingHoldSec_ = std::max(0.0, clippingHoldSec_ - dt);

    if (captureState_ == CaptureState::WaitingForRearm && blockRmsDb >= rearmThresholdDb) {
        waitingRingSec_ += dt;
        if (liveTuner_.valid)
            waitingUnpitchedNoiseSec_ = 0.0;
        else
            waitingUnpitchedNoiseSec_ += dt;
    } else {
        waitingRingSec_ = 0.0;
        waitingUnpitchedNoiseSec_ = 0.0;
    }

    const bool hasWrongPitch = liveTuner_.valid &&
        targetF0 > 0.0 &&
        std::isfinite(liveTuner_.frequencyHz) &&
        liveTuner_.frequencyHz > 0.0 &&
        std::abs(1200.0 * std::log2(liveTuner_.frequencyHz / targetF0)) > kOutOfTuneThresholdCents;
    if (hasWrongPitch)
        wrongPitchSec_ += dt;
    else
        wrongPitchSec_ = 0.0;

    const bool lowLevelSignal = (captureState_ == CaptureState::Armed) &&
        (blockRmsDb < onsetThresholdDb) &&
        (liveTuner_.valid ||
         (noiseFloorMeasured_ &&
          blockRmsDb > std::max(noiseFloorDb + kLowLevelAboveNoiseDb, kLowLevelMinDbfs)));
    if (lowLevelSignal) {
        lowLevelSec_ += dt;
        if (lowLevelSec_ >= kLowLevelTriggerSec)
            lowLevelHoldSec_ = kLowLevelHoldSec;
    } else {
        lowLevelSec_ = 0.0;
        lowLevelHoldSec_ = std::max(0.0, lowLevelHoldSec_ - dt);
    }

    // Priority 1: Input clipping.
    if (clippingHoldSec_ > 0.0) {
        captureHint_ = "Input clipping. Lower input gain or pluck softer.";
        return;
    }

    // Priority 2: Wrong string / out-of-tune pitch currently audible.
    if (wrongPitchSec_ >= kWrongPitchTriggerSec) {
        captureHint_ = formatWrongPitchHintLocked(liveTuner_.frequencyHz, targetF0);
        return;
    }

    // Priority 3: WaitingForRearm blocked by noise or persistent ringing.
    if (captureState_ == CaptureState::WaitingForRearm) {
        if (waitingUnpitchedNoiseSec_ >= kNoiseBlockHintTriggerSec) {
            captureHint_ = "Too much background noise. Move the mic closer.";
            return;
        }
        if (waitingRingSec_ >= kRingingHintTriggerSec) {
            if (!postRejectionHintActive_ || captureHint_.empty()) {
                captureHint_ = "Still ringing. Mute, then pluck string " + activeStr + " again.";
            }
            return;
        }
        if (!postRejectionHintActive_)
            captureHint_.clear();
        return;
    }

    // Priority 4: Audible signal too quiet to trigger capture while Armed.
    if (lowLevelHoldSec_ > 0.0) {
        captureHint_ = "Too quiet. Move the mic closer, raise gain, or pluck firmer.";
        return;
    }

    // Priority 5: High measured background noise floor while waiting unpitched.
    if (noiseFloorMeasured_ &&
        profile_.inputEnvironment.noiseFloorDbfs > static_cast<float>(kHighNoiseFloorDbfs) &&
        blockRmsDb > -52.0 &&
        !liveTuner_.valid) {
        captureHint_ = "Too much background noise. Move the mic closer.";
        return;
    }

    // Priority 6: Retain actionable post-rejection hint until retried or tuned on target.
    if (postRejectionHintActive_) {
        if (lastRejectionReason_ == "out_of_tune" &&
            liveTuner_.valid &&
            targetF0 > 0.0 &&
            std::abs(1200.0 * std::log2(liveTuner_.frequencyHz / targetF0)) <= kOutOfTuneThresholdCents) {
            postRejectionHintActive_ = false;
            captureHint_.clear();
        }
        return;
    }

    captureHint_.clear();
}

void CalibrationSession::updateStatusMessageLocked()
{
    switch (phase_) {
    case CalibrationPhase::Idle:
        statusMessage_ = "Ready to calibrate.";
        break;
    case CalibrationPhase::NoiseFloor:
        statusMessage_ = "Measuring silence and mains hum — keep hands off strings.";
        break;
    case CalibrationPhase::OpenPluck: {
        const StringSpec spec = config_.tuning.stringSpec(activeStringNumber_);
        const std::string label = midiNoteToLabel(spec.midiNote);
        const int done = static_cast<int>(acceptedOpenTakes_.size());
        statusMessage_ = "Pluck String " + std::to_string(activeStringNumber_) +
            " (" + label + ") open (" + std::to_string(done) + "/" +
            std::to_string(config_.plucksPerString) + ").";
        break;
    }
    case CalibrationPhase::Fret12Pluck: {
        const StringSpec spec = config_.tuning.stringSpec(activeStringNumber_);
        const std::string label = midiNoteToLabel(spec.midiNote);
        const int done = static_cast<int>(acceptedFret12Takes_.size());
        statusMessage_ = "Pluck String " + std::to_string(activeStringNumber_) +
            " (" + label + ") at Fret 12 (" + std::to_string(done) + "/" +
            std::to_string(config_.plucksPerString) + ").";
        break;
    }
    case CalibrationPhase::Completed:
        statusMessage_ = "Calibration complete.";
        break;
    }
}

double CalibrationSession::currentTargetF0Locked() const noexcept
{
    if (!active_)
        return 0.0;
    if (phase_ == CalibrationPhase::OpenPluck)
        return config_.tuning.stringSpec(activeStringNumber_).targetHz;
    if (phase_ == CalibrationPhase::Fret12Pluck)
        return 2.0 * config_.tuning.stringSpec(activeStringNumber_).targetHz;
    return 0.0;
}

std::size_t CalibrationSession::tunerFrameSizeLocked(double targetF0Hz) const noexcept
{
    // Always span down to kMinFrequencyHz so free chromatic tuning and
    // wrong-string detection during guided calibration stay unbiased across
    // the full [20, 1400] Hz range with a ~35 ms YIN integration window.
    std::size_t frame = PitchTracker::minFrameSizeFor(PitchTracker::kMinFrequencyHz, sampleRate_);
    if (targetF0Hz > 0.0 && std::isfinite(targetF0Hz)) {
        frame = std::max(frame, PitchTracker::minFrameSizeFor(0.5 * targetF0Hz, sampleRate_));
        const double resolveSamples =
            PitchTracker::kMinRefineSeparationBins * sampleRate_ / targetF0Hz;
        while (static_cast<double>(frame) < resolveSamples && frame < kTunerWindowSize)
            frame <<= 1;
    }
    return std::min(frame, kTunerWindowSize);
}

void CalibrationSession::pushTunerSamplesLocked(std::span<const float> chunk)
{
    const double targetF0 = currentTargetF0Locked();
    const std::size_t frameLen = tunerFrameSizeLocked(targetF0);

    for (float s : chunk) {
        tunerRing_[tunerWritePos_] = s;
        tunerWritePos_ = (tunerWritePos_ + 1) % kTunerWindowSize;
        if (tunerFilled_ < kTunerWindowSize)
            ++tunerFilled_;
        ++tunerHopCounter_;

        if (tunerHopCounter_ >= tunerHopSize_ && tunerFilled_ >= 2048) {
            tunerHopCounter_ = 0;
            // During initial warmup (< frameLen), analyze the largest available
            // power-of-two window (>= 2048) so the free chromatic tuner locks
            // immediately instead of staying blank until the full ring fills.
            const std::size_t activeLen = (tunerFilled_ >= frameLen)
                ? frameLen
                : std::max<std::size_t>(2048, prevPowerOfTwo(tunerFilled_));

            // Linearize the newest activeLen samples (oldest -> newest) into tunerWork_.
            const std::size_t start = (tunerWritePos_ + kTunerWindowSize - activeLen) % kTunerWindowSize;
            const std::size_t firstLen = std::min(activeLen, kTunerWindowSize - start);
            std::copy_n(tunerRing_.data() + start, firstLen, tunerWork_.data());
            if (firstLen < activeLen)
                std::copy_n(tunerRing_.data(), activeLen - firstLen, tunerWork_.data() + firstLen);

            liveTuner_ = pitchTracker_.analyzeFrame(
                std::span<const float>(tunerWork_.data(), activeLen), targetF0);
        }
    }
}

void CalibrationSession::handlePluckSampleBlockLocked(std::span<const float> block)
{
    const std::size_t captureTargetSamples =
        static_cast<std::size_t>(std::round(kPluckCaptureDurationSec * sampleRate_));
    const double onsetThresholdDb = std::max(
        static_cast<double>(profile_.inputEnvironment.noiseFloorDbfs) + kOnsetAboveNoiseDb,
        kOnsetMinLevelDb);

    std::size_t pos = 0;
    while (pos < block.size() &&
           (phase_ == CalibrationPhase::OpenPluck || phase_ == CalibrationPhase::Fret12Pluck)) {
        if (captureState_ == CaptureState::Capturing) {
            const std::size_t remaining = (captureTargetSamples > pluckBuffer_.size())
                ? (captureTargetSamples - pluckBuffer_.size())
                : 0;
            const std::size_t toCopy = std::min(remaining, block.size() - pos);
            const auto slice = block.subspan(pos, toCopy);
            if (computeBlockPeakDb(slice) >= kClipLimitDbfs) {
                clippingHoldSec_ = kClippingHoldSec;
                captureHint_ = "Input clipping. Lower input gain or pluck softer.";
            }
            pluckBuffer_.insert(
                pluckBuffer_.end(),
                block.begin() + static_cast<std::ptrdiff_t>(pos),
                block.begin() + static_cast<std::ptrdiff_t>(pos + toCopy));
            pos += toCopy;

            captureProgress_ = (captureTargetSamples > 0)
                ? std::clamp(
                    static_cast<double>(pluckBuffer_.size()) / static_cast<double>(captureTargetSamples),
                    0.0,
                    1.0)
                : 1.0;

            if (pluckBuffer_.size() >= captureTargetSamples)
                finalizeCapturedPluckLocked();
            continue;
        }

        // Accumulate into 256-sample onset analysis frames.
        const std::size_t space = kAnalysisHopSize - onsetAccumCount_;
        const std::size_t toTake = std::min(space, block.size() - pos);
        std::copy_n(
            block.data() + pos,
            toTake,
            onsetAccum_.data() + onsetAccumCount_);
        onsetAccumCount_ += toTake;
        pos += toTake;

        if (onsetAccumCount_ < kAnalysisHopSize)
            break;

        onsetAccumCount_ = 0;
        const double blockRmsDb = computeBlockRmsDb(onsetAccum_);
        const double blockPeakDb = computeBlockPeakDb(onsetAccum_);
        bool triggerCapture = false;

        const double fluxReferenceDb = fluxReferenceDbLocked();

        if (captureState_ == CaptureState::WaitingForRearm) {
            ++refractoryBlocks_;
            if (blockRmsDb < onsetThresholdDb - kRearmQuietMarginDb) {
                ++quietRearmBlocks_;
                if (quietRearmBlocks_ >= quietRearmRequiredBlocks_) {
                    captureState_ = CaptureState::Armed;
                    quietRearmBlocks_ = 0;
                    waitingRingSec_ = 0.0;
                    waitingUnpitchedNoiseSec_ = 0.0;
                }
            } else {
                quietRearmBlocks_ = 0;
                if (refractoryBlocks_ >= refractoryFluxBlocks_ &&
                    blockRmsDb > onsetThresholdDb &&
                    (blockRmsDb - fluxReferenceDb) >= kFluxJumpDb) {
                    triggerCapture = true;
                }
            }
        } else if (captureState_ == CaptureState::Armed) {
            if (blockRmsDb > onsetThresholdDb)
                triggerCapture = true;
        }

        pushFluxHistoryLocked(blockRmsDb);

        if (triggerCapture) {
            resetWaitingHintsLocked(true);
            if (blockPeakDb >= kClipLimitDbfs) {
                clippingHoldSec_ = kClippingHoldSec;
                captureHint_ = "Input clipping. Lower input gain or pluck softer.";
            }

            pluckBuffer_.clear();
            pluckBuffer_.reserve(captureTargetSamples + kAnalysisHopSize);

            // Prepend up to ~15 ms of real pre-roll so ramped acoustic attacks
            // and rise time are preserved cleanly.
            const std::size_t preRollToCopy = std::min(
                preRollFilled_,
                std::min(kPreRollMaxSize, static_cast<std::size_t>(std::round(kPreRollDurationSec * sampleRate_))));
            if (preRollToCopy > 0) {
                const std::size_t startIdx =
                    (preRollWritePos_ + kPreRollMaxSize - preRollToCopy) % kPreRollMaxSize;
                for (std::size_t i = 0; i < preRollToCopy; ++i)
                    pluckBuffer_.push_back(preRollRing_[(startIdx + i) % kPreRollMaxSize]);
            }

            pluckBuffer_.insert(pluckBuffer_.end(), onsetAccum_.begin(), onsetAccum_.end());
            captureState_ = CaptureState::Capturing;
            captureProgress_ = (captureTargetSamples > 0)
                ? std::clamp(
                    static_cast<double>(pluckBuffer_.size()) / static_cast<double>(captureTargetSamples),
                    0.0,
                    1.0)
                : 1.0;

            if (pluckBuffer_.size() >= captureTargetSamples)
                finalizeCapturedPluckLocked();
        } else {
            // Save non-trigger block into pre-roll ring for the next onset.
            for (float s : onsetAccum_) {
                preRollRing_[preRollWritePos_] = s;
                preRollWritePos_ = (preRollWritePos_ + 1) % kPreRollMaxSize;
                if (preRollFilled_ < kPreRollMaxSize)
                    ++preRollFilled_;
            }
            updateWaitingHintLocked(blockRmsDb, blockPeakDb, onsetThresholdDb);
        }
    }
}

void CalibrationSession::finalizeCapturedPluckLocked()
{
    const double targetF0 = currentTargetF0Locked();
    const PluckAnalysisResult res = CalibrationAnalyzer::analyzePluck(
        pluckBuffer_, sampleRate_, targetF0, profile_.inputEnvironment.noiseFloorDbfs);

    // Seed the flux peak-hold with end-of-capture energy so the still-ringing
    // tail is never mistaken for a fresh re-pluck.
    seedFluxHistoryFromCaptureLocked();

    resetCaptureStateLocked(CaptureState::WaitingForRearm);

    if (!res.valid) {
        lastRejectionReason_ = res.rejectionReason;
        statusMessage_ = formatRejectionMessage(res.rejectionReason);
        resetWaitingHintsLocked(false);
        postRejectionHintActive_ = true;

        const std::string activeStr = std::to_string(activeStringNumber_);
        if (res.rejectionReason == "clipping") {
            clippingHoldSec_ = kClippingHoldSec;
            captureHint_ = "Input clipping. Lower input gain or pluck softer.";
        } else if (res.rejectionReason == "too_quiet") {
            if (noiseFloorMeasured_ &&
                profile_.inputEnvironment.noiseFloorDbfs > static_cast<float>(kHighNoiseFloorDbfs)) {
                captureHint_ = "Too quiet over background noise. Move the mic closer or pluck firmer.";
            } else {
                captureHint_ = "Too quiet. Move the mic closer, raise gain, or pluck firmer.";
            }
        } else if (res.rejectionReason == "out_of_tune") {
            captureHint_ = formatWrongPitchHintLocked(res.f0Hz, targetF0);
        } else if (res.rejectionReason == "low_clarity" || res.rejectionReason == "insufficient_partials") {
            if (noiseFloorMeasured_ &&
                profile_.inputEnvironment.noiseFloorDbfs > static_cast<float>(kHighNoiseFloorDbfs)) {
                captureHint_ = "Unclear note in background noise. Move the mic closer and mute other strings.";
            } else {
                captureHint_ = "Unclear note. Mute other strings, then pluck string " +
                    activeStr + " cleanly.";
            }
        } else {
            captureHint_ = "Mute briefly, then pluck string " + activeStr + " again.";
        }
        return;
    }

    lastRejectionReason_.clear();
    lastPartials_ = res.partials;
    resetWaitingHintsLocked(true);

    if (phase_ == CalibrationPhase::OpenPluck) {
        acceptedOpenTakes_.push_back(res);
        if (static_cast<int>(acceptedOpenTakes_.size()) >= config_.plucksPerString) {
            commitOpenTakesLocked();
            acceptedOpenTakes_.clear();
            advanceAfterStringCompleteLocked();
        } else {
            updateStatusMessageLocked();
        }
    } else if (phase_ == CalibrationPhase::Fret12Pluck) {
        acceptedFret12Takes_.push_back(res);
        if (static_cast<int>(acceptedFret12Takes_.size()) >= config_.plucksPerString) {
            commitFret12TakesLocked();
            acceptedFret12Takes_.clear();
            advanceAfterStringCompleteLocked();
        } else {
            updateStatusMessageLocked();
        }
    }
}

void CalibrationSession::commitOpenTakesLocked()
{
    StringCalibrationProfile* sp = profile_.findString(activeStringNumber_);
    if (sp == nullptr || acceptedOpenTakes_.empty())
        return;

    const std::size_t nTakes = acceptedOpenTakes_.size();
    std::vector<double> f0s;
    std::vector<double> bs;
    std::vector<double> logBStds;
    f0s.reserve(nTakes);
    bs.reserve(nTakes);
    logBStds.reserve(nTakes);

    double sumTilt = 0.0;
    double sumCentroid = 0.0;
    double sumHf = 0.0;
    double sumRise = 0.0;
    double sumPickup = 0.0;
    std::size_t woundVotes = 0;

    std::map<int, std::vector<double>> harmFreqs;
    std::map<int, std::vector<double>> harmAmps;
    std::map<int, std::vector<double>> harmDecays;

    for (const auto& t : acceptedOpenTakes_) {
        f0s.push_back(t.f0Hz);
        bs.push_back(t.fletcherB);
        logBStds.push_back(t.logBStd);
        sumTilt += t.spectralTiltDbPerOct;
        sumCentroid += t.spectralCentroidHz;
        sumHf += t.attackHfRatioDb;
        sumRise += t.attackRiseMs;
        sumPickup += t.estimatedPickupRatio;
        if (t.constructionInferred == "wound")
            ++woundVotes;

        for (const auto& p : t.partials) {
            harmFreqs[p.harmonicNumber].push_back(p.measuredHz);
            harmAmps[p.harmonicNumber].push_back(p.amplitudeRelDb);
            harmDecays[p.harmonicNumber].push_back(p.decayDbPerS);
        }
    }

    const double invN = 1.0 / static_cast<double>(nTakes);
    sp->f0Hz = computeMedian(f0s);
    sp->fletcherB0 = computeMedian(bs);

    const double withinStd = computeMedian(logBStds);
    double interStd = 0.0;
    if (nTakes >= 2) {
        double meanLogB = 0.0;
        for (double b : bs)
            meanLogB += std::log(std::max(b, 1.0e-7));
        meanLogB *= invN;

        double varLogB = 0.0;
        for (double b : bs) {
            const double d = std::log(std::max(b, 1.0e-7)) - meanLogB;
            varLogB += d * d;
        }
        interStd = std::sqrt(varLogB / static_cast<double>(nTakes - 1));
    }
    sp->logB0Std = std::clamp(std::hypot(withinStd, interStd), 0.02, 1.0);

    sp->spectralTiltDbPerOct = sumTilt * invN;
    sp->spectralCentroidHz = sumCentroid * invN;
    sp->attackHfRatioDb = sumHf * invN;
    sp->attackRiseMs = sumRise * invN;
    sp->constructionInferred = (woundVotes * 2 >= nTakes) ? "wound" : "plain";

    sp->partialFrequenciesHz.clear();
    sp->partialAmplitudesRelDb.clear();
    sp->partialDecayDbPerS.clear();
    for (const auto& [harmNum, freqs] : harmFreqs) {
        sp->partialFrequenciesHz.push_back(computeMedian(freqs));
        sp->partialAmplitudesRelDb.push_back(computeMedian(harmAmps[harmNum]));
        sp->partialDecayDbPerS.push_back(computeMedian(harmDecays[harmNum]));
    }

    sp->calibrated = true;
    if (activeStringNumber_ < openDoneThisSession_.size())
        openDoneThisSession_[activeStringNumber_] = true;

    if (activeStringNumber_ < stringPickupRatios_.size()) {
        stringPickupRatios_[activeStringNumber_] = sumPickup * invN;
        hasStringPickupRatio_[activeStringNumber_] = true;
    }
    updateInstrumentPickupRatioLocked();
}

void CalibrationSession::commitFret12TakesLocked()
{
    StringCalibrationProfile* sp = profile_.findString(activeStringNumber_);
    if (sp == nullptr || acceptedFret12Takes_.empty())
        return;

    std::vector<double> b12s;
    b12s.reserve(acceptedFret12Takes_.size());
    std::map<int, std::vector<double>> fretDecays;

    for (const auto& t : acceptedFret12Takes_) {
        b12s.push_back(t.fletcherB);
        for (const auto& p : t.partials)
            fretDecays[p.harmonicNumber].push_back(p.decayDbPerS);
    }

    const double b12Med = computeMedian(b12s);
    if (sp->fletcherB0 > 0.0 && b12Med > 0.0) {
        const double gamma = std::log2(b12Med / sp->fletcherB0);
        if (std::isfinite(gamma))
            sp->fretScalingGamma = std::clamp(gamma, 1.2, 3.0);
    }

    // Estimate open-vs-fretted damping delta across low-to-mid partials.
    double deltaSum = 0.0;
    int deltaCount = 0;
    for (std::size_t idx = 0; idx < std::min<std::size_t>(sp->partialDecayDbPerS.size(), 8); ++idx) {
        const int harmNum = static_cast<int>(idx + 1);
        const auto it = fretDecays.find(harmNum);
        if (it != fretDecays.end() && !it->second.empty()) {
            const double d12 = computeMedian(it->second);
            const double dOpen = sp->partialDecayDbPerS[idx];
            if (d12 > 0.0 || dOpen > 0.0) {
                deltaSum += (d12 - dOpen);
                ++deltaCount;
            }
        }
    }
    if (deltaCount > 0)
        sp->frettedDampingDeltaDbPerS = std::clamp(deltaSum / static_cast<double>(deltaCount), 0.0, 25.0);
}

std::uint8_t CalibrationSession::nextPendingStringLocked(bool fret12Pass) const noexcept
{
    const int count = static_cast<int>(config_.tuning.stringCount());
    const int active = static_cast<int>(activeStringNumber_);

    auto pending = [&](int s) -> bool {
        const auto idx = static_cast<std::size_t>(s);
        if (fret12Pass)
            return openDoneThisSession_[idx] && !fret12Done_[idx];
        const StringCalibrationProfile* sp = profile_.findString(static_cast<std::uint8_t>(s));
        return sp != nullptr && !sp->calibrated;
    };

    // Natural order walks toward String 1 (low -> high pitch), then wraps to
    // the lowest string so out-of-order selections never skip a string.
    for (int s = active - 1; s >= 1; --s) {
        if (pending(s))
            return static_cast<std::uint8_t>(s);
    }
    for (int s = count; s > active; --s) {
        if (pending(s))
            return static_cast<std::uint8_t>(s);
    }
    return 0;
}

std::uint8_t CalibrationSession::firstPendingFret12StringLocked() const noexcept
{
    for (int s = static_cast<int>(config_.tuning.stringCount()); s >= 1; --s) {
        const auto idx = static_cast<std::size_t>(s);
        if (openDoneThisSession_[idx] && !fret12Done_[idx])
            return static_cast<std::uint8_t>(s);
    }
    return 0;
}

void CalibrationSession::advanceAfterStringCompleteLocked()
{
    if (phase_ == CalibrationPhase::OpenPluck) {
        const std::uint8_t nextStr = nextPendingStringLocked(false);
        if (nextStr >= 1) {
            activeStringNumber_ = nextStr;
            refreshLiveTunerOffsetLocked();
            updateStatusMessageLocked();
            return;
        }

        if (config_.includeFret12Pass) {
            const std::uint8_t firstFret12 = firstPendingFret12StringLocked();
            if (firstFret12 >= 1) {
                phase_ = CalibrationPhase::Fret12Pluck;
                active_ = true;
                activeStringNumber_ = firstFret12;
                acceptedFret12Takes_.clear();
                refreshLiveTunerOffsetLocked();
                updateStatusMessageLocked();
                return;
            }
        }

        phase_ = CalibrationPhase::Completed;
        active_ = false;
        resetWaitingHintsLocked(true);
        refreshLiveTunerOffsetLocked();
        updateStatusMessageLocked();
        return;
    }

    if (phase_ == CalibrationPhase::Fret12Pluck) {
        if (activeStringNumber_ < fret12Done_.size())
            fret12Done_[activeStringNumber_] = true;

        const std::uint8_t nextStr = nextPendingStringLocked(true);
        if (nextStr >= 1) {
            activeStringNumber_ = nextStr;
            refreshLiveTunerOffsetLocked();
            updateStatusMessageLocked();
            return;
        }

        phase_ = CalibrationPhase::Completed;
        active_ = false;
        resetWaitingHintsLocked(true);
        refreshLiveTunerOffsetLocked();
        updateStatusMessageLocked();
    }
}

void CalibrationSession::pushFluxHistoryLocked(double blockRmsDb) noexcept
{
    fluxHistoryDb_[fluxHistoryPos_] = blockRmsDb;
    fluxHistoryPos_ = (fluxHistoryPos_ + 1) % fluxTotalBlocks_;
    if (fluxHistoryCount_ < fluxTotalBlocks_)
        ++fluxHistoryCount_;
}

double CalibrationSession::fluxReferenceDbLocked() const noexcept
{
    if (fluxHistoryCount_ == 0)
        return -120.0;

    // Exclude the newest fluxRampGuardBlocks_ (~20 ms) from the baseline peak-hold
    // once enough history exists so ramped acoustic attacks are measured against
    // the pre-attack ringing tail rather than polluting their own baseline.
    double peak = -120.0;
    if (fluxHistoryCount_ > fluxRampGuardBlocks_) {
        const std::size_t baselineCount = fluxHistoryCount_ - fluxRampGuardBlocks_;
        const std::size_t oldestPos =
            (fluxHistoryPos_ + fluxTotalBlocks_ - fluxHistoryCount_) % fluxTotalBlocks_;
        for (std::size_t i = 0; i < baselineCount; ++i)
            peak = std::max(peak, fluxHistoryDb_[(oldestPos + i) % fluxTotalBlocks_]);
        return peak;
    }

    const std::size_t oldestPos =
        (fluxHistoryPos_ + fluxTotalBlocks_ - fluxHistoryCount_) % fluxTotalBlocks_;
    for (std::size_t i = 0; i < fluxHistoryCount_; ++i)
        peak = std::max(peak, fluxHistoryDb_[(oldestPos + i) % fluxTotalBlocks_]);
    return peak;
}

void CalibrationSession::seedFluxHistoryFromCaptureLocked()
{
    fluxHistoryCount_ = 0;
    fluxHistoryPos_ = 0;
    const std::size_t blocks = std::min(fluxTotalBlocks_, pluckBuffer_.size() / kAnalysisHopSize);
    const std::size_t start = pluckBuffer_.size() - blocks * kAnalysisHopSize;
    for (std::size_t b = 0; b < blocks; ++b) {
        pushFluxHistoryLocked(computeBlockRmsDb(
            std::span<const float>(pluckBuffer_.data() + start + b * kAnalysisHopSize, kAnalysisHopSize)));
    }
}

void CalibrationSession::updateInstrumentPickupRatioLocked()
{
    std::vector<double> ratios;
    for (std::uint8_t s = 1; s <= config_.tuning.stringCount() && s < stringPickupRatios_.size(); ++s) {
        if (hasStringPickupRatio_[s])
            ratios.push_back(stringPickupRatios_[s]);
    }
    if (!ratios.empty())
        profile_.instrument.estimatedPickupRatioXpL0 = computeMedian(ratios);
}

} // namespace choralim::core
