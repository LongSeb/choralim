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
constexpr double kOnsetAboveNoiseDb = 14.0;
constexpr double kOnsetMinLevelDb = -42.0;
constexpr double kRearmQuietMarginDb = 4.0;
constexpr double kFluxJumpDb = 8.0;
constexpr int kQuietBlocksToRearm = 3;    // ~16 ms @ 48 kHz
constexpr int kRefractoryBlocksFlux = 18; // ~96 ms @ 48 kHz
constexpr double kFluxHoldSec = 0.045;    // >= 2 periods of A1 (55 Hz)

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
    updateStatusMessageLocked();
}

void CalibrationSession::startSession()
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& s : profile_.strings)
        s.calibrated = false;

    phase_ = CalibrationPhase::NoiseFloor;
    active_ = true;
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
    }

    captureProgress_ = 0.0;
    lastRejectionReason_.clear();
    resetCaptureStateLocked(CaptureState::Armed);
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

                noiseBuffer_.clear();
                noiseFloorProgress_ = 1.0;
                phase_ = CalibrationPhase::OpenPluck;
                active_ = true;
                activeStringNumber_ = config_.tuning.stringCount();
                captureProgress_ = 0.0;
                lastRejectionReason_.clear();
                resetCaptureStateLocked(CaptureState::Armed);
                updateStatusMessageLocked();

                // Forward any remaining samples in this chunk to OpenPluck.
                if (toTake < chunk.size())
                    handlePluckSampleBlockLocked(chunk.subspan(toTake));
            }
        } else if (phase_ == CalibrationPhase::OpenPluck || phase_ == CalibrationPhase::Fret12Pluck) {
            handlePluckSampleBlockLocked(chunk);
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
    fluxHoldBlocks_ = std::clamp<std::size_t>(
        static_cast<std::size_t>(std::ceil(kFluxHoldSec * sampleRate_ / static_cast<double>(kAnalysisHopSize))),
        2,
        kMaxFluxHistoryBlocks);
    fluxHistoryCount_ = 0;
    fluxHistoryPos_ = 0;
    pitchTracker_.prepare(sampleRate_, config_.tuning.referenceA4Hz());
    profile_.inputEnvironment.sampleRateHz = sampleRate_;

    std::fill(tunerRing_.begin(), tunerRing_.end(), 0.0f);
    tunerWritePos_ = 0;
    tunerFilled_ = 0;
    tunerHopCounter_ = 0;

    noiseBuffer_.clear();
    if (phase_ == CalibrationPhase::NoiseFloor)
        noiseFloorProgress_ = 0.0;
    resetCaptureStateLocked(CaptureState::Armed);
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
    std::size_t frame = 0;
    if (targetF0Hz > 0.0 && std::isfinite(targetF0Hz)) {
        frame = PitchTracker::minFrameSizeFor(0.5 * targetF0Hz, sampleRate_);
        const double resolveSamples =
            PitchTracker::kMinRefineSeparationBins * sampleRate_ / targetF0Hz;
        while (static_cast<double>(frame) < resolveSamples && frame < kTunerWindowSize)
            frame <<= 1;
    } else {
        frame = PitchTracker::minFrameSizeFor(PitchTracker::kMinFrequencyHz, sampleRate_);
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

        if (tunerHopCounter_ >= kAnalysisHopSize && tunerFilled_ >= frameLen) {
            tunerHopCounter_ = 0;
            // Linearize the newest frameLen samples (oldest -> newest) into tunerWork_.
            const std::size_t start = (tunerWritePos_ + kTunerWindowSize - frameLen) % kTunerWindowSize;
            const std::size_t firstLen = std::min(frameLen, kTunerWindowSize - start);
            std::copy_n(tunerRing_.data() + start, firstLen, tunerWork_.data());
            if (firstLen < frameLen)
                std::copy_n(tunerRing_.data(), frameLen - firstLen, tunerWork_.data() + firstLen);

            liveTuner_ = pitchTracker_.analyzeFrame(
                std::span<const float>(tunerWork_.data(), frameLen), targetF0);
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
        bool triggerCapture = false;

        const double fluxReferenceDb = fluxReferenceDbLocked();

        if (captureState_ == CaptureState::WaitingForRearm) {
            ++refractoryBlocks_;
            if (blockRmsDb < onsetThresholdDb - kRearmQuietMarginDb) {
                ++quietRearmBlocks_;
                if (quietRearmBlocks_ >= kQuietBlocksToRearm) {
                    captureState_ = CaptureState::Armed;
                    quietRearmBlocks_ = 0;
                }
            } else {
                quietRearmBlocks_ = 0;
                if (refractoryBlocks_ >= kRefractoryBlocksFlux &&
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
            pluckBuffer_.clear();
            pluckBuffer_.reserve(captureTargetSamples + kAnalysisHopSize);

            // Prepend up to ~10 ms of real pre-roll so attack rise time is preserved.
            const std::size_t preRollToCopy = std::min(
                preRollFilled_,
                std::min(kPreRollMaxSize, static_cast<std::size_t>(std::round(0.010 * sampleRate_))));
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
        return;
    }

    lastRejectionReason_.clear();
    lastPartials_ = res.partials;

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
                updateStatusMessageLocked();
                return;
            }
        }

        phase_ = CalibrationPhase::Completed;
        active_ = false;
        updateStatusMessageLocked();
        return;
    }

    if (phase_ == CalibrationPhase::Fret12Pluck) {
        if (activeStringNumber_ < fret12Done_.size())
            fret12Done_[activeStringNumber_] = true;

        const std::uint8_t nextStr = nextPendingStringLocked(true);
        if (nextStr >= 1) {
            activeStringNumber_ = nextStr;
            updateStatusMessageLocked();
            return;
        }

        phase_ = CalibrationPhase::Completed;
        active_ = false;
        updateStatusMessageLocked();
    }
}

void CalibrationSession::pushFluxHistoryLocked(double blockRmsDb) noexcept
{
    fluxHistoryDb_[fluxHistoryPos_] = blockRmsDb;
    fluxHistoryPos_ = (fluxHistoryPos_ + 1) % fluxHoldBlocks_;
    if (fluxHistoryCount_ < fluxHoldBlocks_)
        ++fluxHistoryCount_;
}

double CalibrationSession::fluxReferenceDbLocked() const noexcept
{
    double peak = -120.0;
    for (std::size_t i = 0; i < fluxHistoryCount_; ++i)
        peak = std::max(peak, fluxHistoryDb_[i]);
    return peak;
}

void CalibrationSession::seedFluxHistoryFromCaptureLocked()
{
    fluxHistoryCount_ = 0;
    fluxHistoryPos_ = 0;
    const std::size_t blocks = std::min(fluxHoldBlocks_, pluckBuffer_.size() / kAnalysisHopSize);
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
