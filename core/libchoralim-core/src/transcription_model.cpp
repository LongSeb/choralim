// SPDX-License-Identifier: Apache-2.0
#include <choralim/core/transcription_model.hpp>

#ifdef CHORALIM_ENABLE_ONNX
#include "standard_decoder.hpp"
#if defined(CHORALIM_ONNX_DIRECTML) && !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <onnxruntime_cxx_api.h>
#include <onnxruntime_session_options_config_keys.h>
#ifdef CHORALIM_ONNX_DIRECTML
#include <dml_provider_factory.h>
#endif

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>
#include <string_view>
#include <tuple>
#include <utility>
#endif

#include <stdexcept>
#include <cmath>

namespace choralim::core {

static constexpr int kStandardOpen[] = {64, 59, 55, 50, 45, 40};

bool supportsStandardModel(const GuitarProfile& profile)
{
    if (profile.instrument.stringCount != 6 || profile.strings.size() != 6 ||
        profile.instrument.referenceA4Hz != 440.0)
        return false;
    for (std::uint8_t s = 1; s <= 6; ++s) {
        const auto* string = profile.findString(s);
        if (!string || string->midiNote != kStandardOpen[s - 1] ||
            !(std::abs(string->targetHz - Tuning::midiToHz(string->midiNote)) < 0.01))
            return false;
    }
    return true;
}

#ifdef CHORALIM_ENABLE_ONNX
namespace {

constexpr int kStrings = 7;
constexpr int kFrets = 25;
constexpr int kFeatureChannels = 8;
constexpr int kConditioningSize = 64;
constexpr int kArticulations = 6;
constexpr std::size_t kDynamicChunk = 128;
constexpr std::size_t kContextFrames = 4;
constexpr double kContourBaseMidi = 28.0;
constexpr double kContourBinsPerSemitone = 3.0;
constexpr double kA4Hz = 440.0;
constexpr auto kFeaturesPerFrame = std::size_t{kFeatureChannels} * kVqtBins;
constexpr std::array kInputNames{"features", "conditioning"};
constexpr std::array kOutputNames{"contour", "onset", "frame", "offset", "velocity", "articulation"};
constexpr auto kCpuProvider = "CPUExecutionProvider";
static_assert(kFretSlots == kStrings * kFrets);

struct HarmonicShift {
    int bins;
    float fraction;
};

const std::array<HarmonicShift, kFeatureChannels - 3> kHarmonicShifts = [] {
    std::array<HarmonicShift, kFeatureChannels - 3> shifts{};
    for (std::size_t i = 0; i < shifts.size(); ++i) {
        const double offset = 36.0 * std::log2(static_cast<double>(i + 2));
        const int bins = static_cast<int>(offset);
        shifts[i] = {bins, static_cast<float>(offset - bins)};
    }
    return shifts;
}();

std::array<float, kConditioningSize> encodeProfile(const GuitarProfile& profile)
{
    const double pickup = profile.instrument.estimatedPickupRatioXpL0;
    if (!std::isfinite(pickup) || pickup < 0.0 || pickup > 1.0)
        throw std::invalid_argument("Invalid guitar profile pickup ratio for ONNX inference");

    std::array<float, kConditioningSize> values{};
    for (const auto& string : profile.strings) {
        const auto start = static_cast<std::size_t>(string.stringIndex - 1) * 5;
        values[start] = static_cast<float>(std::log2(string.f0Hz) - std::log2(kA4Hz));
        values[start + 1] = static_cast<float>(std::log10(std::max(string.fletcherB0, 1.0e-8)));
        values[start + 2] = static_cast<float>(string.midiNote) / 127.0f;
        values[start + 3] = static_cast<float>(pickup);
        values[start + 4] = static_cast<float>(profile.instrument.stringCount) / kStrings;
    }
    return values;
}

void packFeatures(std::span<const FeatureFrame> frames, std::size_t time, std::span<float> values)
{
    std::fill(values.begin(), values.end(), 0.0f);
    for (std::size_t t = 0; t < frames.size(); ++t) {
        const auto& feature = frames[t];
        for (int bin = 0; bin < kVqtBins; ++bin) {
            const auto index = [bin, t, time](std::size_t channel) {
                return (channel * kVqtBins + static_cast<std::size_t>(bin)) * time + t;
            };
            const auto raw = feature.raw[bin];
            const auto harmonic = feature.harmonic[bin];
            const auto percussive = feature.percussive[bin];
            if (!std::isfinite(raw) || !std::isfinite(harmonic) || !std::isfinite(percussive))
                throw std::invalid_argument("ONNX inference expects finite VQT features");
            values[index(0)] = raw;
            values[index(1)] = harmonic;
            values[index(2)] = percussive;
            for (std::size_t h = 0; h < kHarmonicShifts.size(); ++h) {
                const auto [bins, fraction] = kHarmonicShifts[h];
                const auto shifted = bin + bins;
                if (shifted < kVqtBins - 1) {
                    values[index(h + 3)] = std::lerp(feature.harmonic[shifted],
                                                     feature.harmonic[shifted + 1], fraction);
                } else if (shifted == kVqtBins - 1 && fraction == 0.0f) {
                    values[index(h + 3)] = feature.harmonic[shifted];
                }
            }
        }
    }
}

struct PositionEvidence {
    std::size_t slot;
    double hz;
    float accumulated = 0.0f;
};

struct PitchTrack {
    std::vector<PositionEvidence> positions;
    std::size_t lastSlot = 0;
    std::size_t length = 0;
    double weightedPitch = 0.0;
    double pitchWeight = 0.0;
    bool priorAvailable = false;
    bool startedWithOnset = false;
    bool wasOnset = false;
    bool wasSounding = false;
    NoteObservation note;
};

struct ContourPitch {
    double hz;
    float strength;
};

ContourPitch contourNear(const ModelFrame& frame, double nominalHz)
{
    const auto midi = Tuning::hzToMidi(nominalHz, kA4Hz);
    const auto center = (midi - kContourBaseMidi) * kContourBinsPerSemitone;
    if (center < -1.5 || center > kContourBins - 1 + 1.5)
        return {nominalHz, 0.0f};

    const auto first = std::max(0, static_cast<int>(std::ceil(center - 1.5)));
    const auto last = std::min(kContourBins - 1, static_cast<int>(std::floor(center + 1.5)));
    auto strongest = first;
    for (int bin = first + 1; bin <= last; ++bin) {
        if (frame.contour[bin] > frame.contour[strongest])
            strongest = bin;
    }
    const auto activation = frame.contour[strongest];
    if (activation < 0.4f)
        return {nominalHz, activation};

    // Refine the strongest bin using its immediate neighbors within this pitch.
    double weightedBin = strongest * static_cast<double>(activation);
    double total = activation;
    for (int bin = std::max(first, strongest - 1); bin <= std::min(last, strongest + 1); ++bin) {
        if (bin == strongest)
            continue;
        const auto weight = std::max(0.0f, frame.contour[bin] - 0.4f);
        weightedBin += bin * static_cast<double>(weight);
        total += weight;
    }
    const auto pitch = kContourBaseMidi + (weightedBin / total) / kContourBinsPerSemitone;
    return {Tuning::midiToHz(pitch, kA4Hz), activation};
}

class NoteDecoder {
public:
    explicit NoteDecoder(const GuitarProfile& profile)
    {
        // Equivalent positions for a pitch share one event and retain individual
        // priors for the fretboard solver.
        tracks_.resize(128 + kFrets - 1);
        for (std::uint8_t s = 1; s <= profile.instrument.stringCount; ++s) {
            const auto& string = *profile.findString(s);
            for (int fret = 0; fret < kFrets; ++fret) {
                const auto slot = static_cast<std::size_t>(s - 1) * kFrets + fret;
                const auto hz = string.f0Hz * std::exp2(fret / 12.0);
                if (!std::isfinite(hz))
                    throw std::invalid_argument("Guitar profile produces a non-finite fretted pitch");
                tracks_[string.midiNote + fret].positions.push_back({slot, hz});
            }
        }
        std::erase_if(tracks_, [](const auto& track) { return track.positions.empty(); });
    }

    void consume(const ModelFrame& frame, double time)
    {
        for (auto& track : tracks_)
            update(track, frame, time);
    }

    std::vector<NoteObservation> finish(double endTime)
    {
        for (auto& track : tracks_)
            close(track, endTime);
        std::ranges::sort(notes_, [](const auto& a, const auto& b) {
            return std::tie(a.onsetSec, a.pitchHz, a.offsetSec) < std::tie(b.onsetSec, b.pitchHz, b.offsetSec);
        });
        return std::move(notes_);
    }

private:
    void close(PitchTrack& track, double time)
    {
        if (track.length >= 2 || (track.length == 1 && track.startedWithOnset)) {
            auto& note = track.note;
            note.offsetSec = time;
            note.pitchHz = track.weightedPitch / track.pitchWeight;
            if (track.priorAvailable) {
                note.fretPrior.emplace();
                for (const auto& position : track.positions)
                    (*note.fretPrior)[position.slot] = position.accumulated / static_cast<float>(track.length);
            }
            notes_.push_back(std::move(note));
        }
        track.length = 0;
    }

    void update(PitchTrack& track, const ModelFrame& frame, double time)
    {
        const auto* best = &track.positions.front();
        float bestScore = 0.0f;
        float onset = 0.0f;
        float sustain = 0.0f;
        for (const auto& position : track.positions) {
            const auto slot = position.slot;
            const auto score = std::max(frame.onset[slot], frame.frame[slot]);
            if (score > bestScore) {
                best = &position;
                bestScore = score;
            }
            onset = std::max(onset, frame.onset[slot]);
            sustain = std::max(sustain, frame.frame[slot]);
        }

        const auto contour = contourNear(frame, best->hz);
        const bool onsetHigh = onset >= 0.55f;
        const bool attack = onsetHigh && !track.wasOnset;
        const bool sounding = sustain >= 0.55f || contour.strength >= 0.65f;
        const bool sustaining = sustain >= 0.4f || contour.strength >= 0.4f || onsetHigh;
        if (track.length != 0 && (attack || frame.offset[track.lastSlot] >= 0.55f || !sustaining))
            close(track, time);

        const bool start = attack || (sounding && !track.wasSounding && frame.offset[best->slot] < 0.55f);
        if (track.length == 0 && start) {
            track.note = {};
            track.note.onsetSec = time;
            track.note.legato = frame.articulation[0] < 0.5f &&
                std::max(frame.articulation[1], frame.articulation[2]) >= 0.5f;
            track.weightedPitch = 0.0;
            track.pitchWeight = 0.0;
            track.startedWithOnset = attack;
            track.priorAvailable = false;
            for (auto& position : track.positions)
                position.accumulated = 0.0f;
        }

        if (track.length != 0 || start) {
            // NoteObservation has one pitch. Anchor it near the attack so later
            // pitch movement doesn't change the note's candidate fret positions.
            if (track.length < 4) {
                const double weight = std::max(0.1f, contour.strength);
                track.weightedPitch += contour.hz * weight;
                track.pitchWeight += weight;
                track.note.velocity = std::max(track.note.velocity, static_cast<double>(frame.velocity));
            }
            if (bestScore >= 0.4f || track.length == 0)
                track.lastSlot = best->slot;
            track.priorAvailable |= bestScore >= 0.4f;
            for (auto& position : track.positions) {
                const auto slot = position.slot;
                position.accumulated += std::max(frame.onset[slot], frame.frame[slot]);
            }
            ++track.length;
        }
        track.wasOnset = onsetHigh;
        track.wasSounding = sounding;
    }

    std::vector<PitchTrack> tracks_;
    std::vector<NoteObservation> notes_;
};

std::vector<std::int64_t> floatShape(const Ort::TypeInfo& info, const char* name)
{
    if (info.GetONNXType() != ONNX_TYPE_TENSOR)
        throw std::runtime_error(std::string("Expected an ONNX tensor for '") + name + "'");
    const auto tensor = info.GetTensorTypeAndShapeInfo();
    if (tensor.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT)
        throw std::runtime_error(std::string("Expected a float32 ONNX tensor for '") + name + "'");
    return tensor.GetShape();
}

// Only the time axis may be dynamic. The declared and concrete output shapes
// are checked separately because a dynamic graph can return the wrong length.
void checkShape(std::span<const std::int64_t> actual, std::span<const std::int64_t> expected,
                const char* name, bool dynamicTime = false)
{
    if (actual.size() == expected.size()) {
        bool matches = true;
        for (std::size_t i = 0; i < expected.size(); ++i)
            matches &= actual[i] == expected[i] || (i == 1 && dynamicTime && actual[i] == -1);
        if (matches)
            return;
    }
    throw std::runtime_error(std::string("Unexpected ONNX tensor shape for '") + name + "'");
}

std::vector<std::int64_t> namedShape(const Ort::Session& session, const char* name, bool input)
{
    Ort::AllocatorWithDefaultOptions allocator;
    const auto count = input ? session.GetInputCount() : session.GetOutputCount();
    for (std::size_t i = 0; i < count; ++i) {
        const auto actual = input ? session.GetInputNameAllocated(i, allocator)
                                  : session.GetOutputNameAllocated(i, allocator);
        if (std::string_view(actual.get()) == name)
            return floatShape(input ? session.GetInputTypeInfo(i) : session.GetOutputTypeInfo(i), name);
    }
    throw std::runtime_error(std::string("Missing ONNX tensor '") + name + "'");
}

std::vector<std::int64_t> outputShape(std::size_t head, std::int64_t time)
{
    if (head >= 1 && head <= 3)
        return {1, time, kStrings, kFrets};
    const auto width = head == 0 ? kContourBins : (head == 4 ? 1 : kArticulations);
    return {1, time, width};
}

std::int64_t checkContract(const Ort::Session& session)
{
    if (session.GetInputCount() != kInputNames.size() || session.GetOutputCount() != kOutputNames.size())
        throw std::runtime_error("ChoralimNet-v1 expects exactly two inputs and six outputs");
    const auto features = namedShape(session, kInputNames[0], true);
    if (features.size() != 4 || features[3] == 0 || features[3] < -1)
        throw std::runtime_error("Invalid time axis in ONNX 'features' tensor");
    const auto time = features[3];
    const std::array<std::int64_t, 4> featureShape{1, kFeatureChannels, kVqtBins, time};
    const std::array<std::int64_t, 2> conditioningShape{1, kConditioningSize};
    checkShape(features, featureShape, kInputNames[0]);
    checkShape(namedShape(session, kInputNames[1], true), conditioningShape, kInputNames[1]);
    for (std::size_t i = 0; i < kOutputNames.size(); ++i)
        checkShape(namedShape(session, kOutputNames[i], false), outputShape(i, time), kOutputNames[i], true);
    return time;
}

float logitToProbability(float logit)
{
    if (!std::isfinite(logit))
        throw std::runtime_error("ONNX model produced a non-finite logit");
    if (logit >= 0.0f)
        return 1.0f / (1.0f + std::exp(-logit));
    const auto value = std::exp(logit);
    return value / (1.0f + value);
}

ModelFrame readModelFrame(const std::array<const float*, kOutputNames.size()>& data, std::size_t t)
{
    ModelFrame frame;
    const auto decode = [t](const float* src, auto& dst) {
        std::transform(src + t * dst.size(), src + (t + 1) * dst.size(), dst.begin(), logitToProbability);
    };
    decode(data[0], frame.contour);
    decode(data[1], frame.onset);
    decode(data[2], frame.frame);
    decode(data[3], frame.offset);
    frame.velocity = data[4][t];
    if (!std::isfinite(frame.velocity) || frame.velocity < 0.0f || frame.velocity > 1.0f)
        throw std::runtime_error("ONNX 'velocity' must be finite and in [0,1]");
    decode(data[5], frame.articulation);
    return frame;
}

// Run on every third native frame. Keep a full receptive field on both
// sides of internal chunk boundaries, then find attacks on one timeline.
std::vector<NoteObservation> standardNotes(Ort::Session& session,
        std::span<const FeatureFrame> frames, const GuitarProfile& profile)
{
    if (!supportsStandardModel(profile))
        throw std::invalid_argument("This model requires a six-string guitar in E standard at A4 = 440 Hz.");
    constexpr std::size_t chunk = 160, context = 32;
    constexpr auto pitches = detail::kStandardPitches, channels = detail::kStandardChannels;
    constexpr std::array<std::int64_t, 3> inputShape{1, chunk, kVqtBins};
    constexpr std::array<std::int64_t, 4> scoresShape{1, chunk, pitches, channels};
    constexpr const char* inputName = "vqt16";
    constexpr const char* outputName = "notes6";
    checkShape(namedShape(session, inputName, true), inputShape, inputName);
    checkShape(namedShape(session, outputName, false), scoresShape, outputName);
    const auto count = (frames.size() + 2) / 3;
    std::vector<float> scores(count * pitches * channels);
    std::vector<float> input(chunk * kVqtBins);
    const auto cpu = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    for (std::size_t first = 0; first < count;) {
        const auto start = first - std::min(context, first);
        const auto length = std::min(chunk, count - start);
        const auto stop = start + length == count ? count : start + length - context;
        std::fill(input.begin(), input.end(), 0.0f);
        for (std::size_t t = 0; t < length; ++t) {
            const auto& bins = frames[(start + t) * 3].raw;
            std::copy(bins.begin(), bins.end(), input.data() + t * kVqtBins);
        }
        if (!std::ranges::all_of(input, [](float f) { return f >= 0 && std::isfinite(f); }))
            throw std::invalid_argument("Invalid VQT magnitude");
        auto tensor = Ort::Value::CreateTensor<float>(cpu, input.data(), input.size(),
                                                      inputShape.data(), inputShape.size());
        auto out = session.Run(Ort::RunOptions{nullptr}, &inputName, &tensor, 1, &outputName, 1);
        checkShape(floatShape(out.front().GetTypeInfo(), outputName), scoresShape, outputName);
        const auto* data = out.front().GetTensorData<float>();
        std::copy_n(data + (first - start) * pitches * channels, (stop - first) * pitches * channels,
                    scores.data() + first * pitches * channels);
        first = stop;
    }
    return detail::decodeStandardScores(frames, scores);
}

} // namespace

std::vector<NoteObservation> detail::decodeStandardScores(std::span<const FeatureFrame> frames,
                                                          std::span<const float> scores)
{
    constexpr auto pitches = kStandardPitches, channels = kStandardChannels;
    const auto count = (frames.size() + 2) / 3;
    if (scores.size() != count * pitches * channels)
        throw std::invalid_argument("Invalid compact note score dimensions");
    if (!std::ranges::all_of(scores, [](float f) { return std::isfinite(f); }))
        throw std::runtime_error("Non-finite note scores");

    std::vector<NoteObservation> notes;
    if (frames.empty())
        return notes;
    const auto seconds = [&](std::size_t t) {
        const auto sample = t == count ? frames.back().sample + kAnalysisHop : frames[t * 3].sample;
        return static_cast<double>(sample) / kAnalysisRate;
    };
    // Training gives sustained frames 3x weight and labels at least two
    // frames per note. Full log(3) correction clips quiet tails in room
    // recordings. Half that bias balances early and late releases.
    constexpr float kSustainThreshold = 0.54930615f;
    constexpr float strongAttack = 2.5f;
    const auto onset = [&](std::size_t t, std::size_t p) { return scores[(t * pitches + p) * channels]; };
    const auto isPeak = [&](std::size_t t, std::size_t p) {
        // One event per peak, resolving plateaus towards the first frame.
        for (auto j = t - std::min<std::size_t>(t, 3); j < std::min(t + 4, count); ++j)
            if (onset(j, p) > onset(t, p) || (j < t && onset(j, p) == onset(t, p)))
                return false;
        return true;
    };
    // A quieter attack can belong to a strum if two other strong peaks
    // support the same sweep direction within 48 ms. Simultaneous peaks
    // provide no direction, and recovered notes cannot support each other.
    const auto inStrum = [&](std::size_t t, std::size_t p) {
        std::size_t up = 0, down = 0;
        for (std::size_t q = 0; q < pitches; ++q) {
            if (q == p)
                continue;
            for (auto j = t - std::min<std::size_t>(t, 3); j < std::min(t + 4, count); ++j) {
                if (j == t || onset(j, q) < strongAttack || !isPeak(j, q))
                    continue;
                auto& support = (j < t) == (q < p) ? up : down;
                if (++support == 2)
                    return true;
                break;
            }
        }
        return false;
    };
    for (std::size_t p = 0; p < pitches; ++p) {
        const auto row = [&](std::size_t t) { return scores.data() + (t * pitches + p) * channels; };
        const auto release = [&](std::size_t t, std::size_t limit) {
            auto end = std::min(t + 2, limit);
            while (end < limit && (row(end)[1] > kSustainThreshold ||
                                   (end + 1 < limit && row(end + 1)[1] > kSustainThreshold)))
                ++end;
            return end;
        };
        std::vector<std::size_t> attacks;
        for (std::size_t t = 0; t < count; ++t) {
            const auto score = row(t)[0];
            if (score < 1.0f || !isPeak(t, p))
                continue;
            if (score < strongAttack) {
                // Split only a still-ringing pitch from a recent, confident
                // strike. Allow a short release, but require another 48 ms
                // of ringing and leave 128 ms between detected attacks.
                constexpr std::size_t minSpacing = 8, maxAge = 32;
                if (attacks.empty() || row(attacks.back())[0] < strongAttack
                    || t - attacks.back() < minSpacing || t - attacks.back() > maxAge
                    || t + 3 >= count || !inStrum(t, p)
                    || release(attacks.back(), t + 4) < t + 4)
                    continue;
                // Energy from neighbouring strings can lift the onset score
                // while this string just decays. Compare equal 64 ms windows
                // at its own fundamental before accepting the extra attack.
                const auto bin = 36 + p * 3;
                double before = 0, after = 0;
                for (std::size_t j = 0; j < 4; ++j) {
                    before += frames[(t - 4 + j) * 3].raw[bin];
                    after += frames[(t + j) * 3].raw[bin];
                }
                if (after <= before)
                    continue;
                bool competing = false;
                for (auto j = t + 1; j < std::min(count, t + minSpacing); ++j)
                    if (row(j)[0] >= strongAttack && isPeak(j, p))
                        competing = true;
                if (competing)
                    continue;
            }
            attacks.push_back(t);
        }
        attacks.push_back(count);
        for (std::size_t i = 1; i < attacks.size(); ++i) {
            const auto t = attacks[i - 1], limit = attacks[i];
            const auto end = release(t, limit);
            NoteObservation note;
            note.onsetSec = seconds(t);
            note.offsetSec = seconds(end);
            const auto midi = static_cast<int>(40 + p);
            note.pitchHz = Tuning::midiToHz(midi);
            auto& prior = note.fretPrior.emplace();
            const auto until = std::min(t + 12, end);
            float level = 0;
            double totalWeight = 0.0;
            std::array<double, 6> accum{};
            for (auto j = t; j < until; ++j) {
                const auto* logits = row(j) + 2;
                const auto maximum = *std::max_element(logits, logits + 6);
                double sum = 0;
                for (int s = 0; s < 6; ++s)
                    sum += std::exp(static_cast<double>(logits[s] - maximum));
                const double w = static_cast<double>(logitToProbability(row(j)[1] - kSustainThreshold)) + 0.1;
                totalWeight += w;
                for (int s = 0; s < 6; ++s)
                    accum[s] += w * std::exp(static_cast<double>(logits[s] - maximum)) / sum;
                if (j < t + 6)
                    level = std::max(level, frames[j * 3].raw[36 + p * 3]);
            }
            for (int s = 0; s < 6; ++s) {
                const int fret = midi - kStandardOpen[s];
                if (fret < 0 || fret >= kFrets)
                    continue;
                prior[s * kFrets + fret] = static_cast<float>(accum[s] / totalWeight);
            }
            note.velocity = std::clamp(std::sqrt(5.0 * level), 0.05, 1.0);
            notes.push_back(std::move(note));
        }
    }
    std::stable_sort(notes.begin(), notes.end(), [](const auto& a, const auto& b) {
        return a.onsetSec < b.onsetSec;
    });
    return notes;
}

namespace {

std::vector<NoteObservation> fullModel(Ort::Session& session, std::span<const FeatureFrame> frames,
                                      const GuitarProfile& profile,
                                      std::array<float, kConditioningSize> conditioning)
{
    const auto staticTime = checkContract(session);
    if (frames.empty())
        return {};
    const auto chunkSize = staticTime > 0 ? static_cast<std::uint64_t>(staticTime) : kDynamicChunk;
    std::vector<float> input;
    if (chunkSize > input.max_size() / kFeaturesPerFrame)
        throw std::runtime_error("ONNX model chunk size exceeds addressable memory");
    const auto capacity = static_cast<std::size_t>(chunkSize);
    const auto context = std::min(kContextFrames, (capacity - 1) / 4);
    const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    const std::array<std::int64_t, 2> conditioningShape{1, kConditioningSize};
    NoteDecoder decoder(profile);
    for (std::size_t next = 0; next < frames.size();) {
        const auto start = next - std::min(next, context);
        const auto count = std::min(capacity, frames.size() - start);
        const auto time = staticTime > 0 ? capacity : count;
        const auto end = start + count;
        const auto commitUntil = end == frames.size() ? end : end - context;
        input.resize(time * kFeaturesPerFrame);
        packFeatures(frames.subspan(start, count), time, input);
        const std::array<std::int64_t, 4> featureShape{1, kFeatureChannels, kVqtBins,
                                                       static_cast<std::int64_t>(time)};
        std::array inputs{
            Ort::Value::CreateTensor<float>(memory, input.data(), input.size(), featureShape.data(), featureShape.size()),
            Ort::Value::CreateTensor<float>(memory, conditioning.data(), conditioning.size(),
                                            conditioningShape.data(), conditioningShape.size())
        };
        auto outputs = session.Run(Ort::RunOptions{nullptr}, kInputNames.data(), inputs.data(), inputs.size(),
                                   kOutputNames.data(), kOutputNames.size());
        std::array<const float*, kOutputNames.size()> data{};
        for (std::size_t h = 0; h < outputs.size(); ++h) {
            checkShape(floatShape(outputs[h].GetTypeInfo(), kOutputNames[h]),
                       outputShape(h, static_cast<std::int64_t>(time)), kOutputNames[h]);
            data[h] = outputs[h].GetTensorData<float>();
        }
        for (; next < commitUntil; ++next) {
            const auto seconds = static_cast<double>(frames[next].sample) / kAnalysisRate;
            decoder.consume(readModelFrame(data, next - start), seconds);
        }
    }
    const auto endTime = (static_cast<double>(frames.back().sample) + kAnalysisHop) / kAnalysisRate;
    return decoder.finish(endTime);
}

std::vector<NoteObservation> runModel(Ort::Session& session, std::span<const FeatureFrame> frames,
                                      const GuitarProfile& profile,
                                      std::array<float, kConditioningSize> conditioning)
{
    auto notes = session.GetInputCount() == 1 && session.GetOutputCount() == 1
        ? standardNotes(session, frames, profile)
        : fullModel(session, frames, profile, conditioning);
    // The velocity head is musical expression, not measured signal level.
    // Estimate SNR from the observed fundamental so the solver can weight
    // calibrated inharmonicity evidence on neural notes as well as DSP notes.
    const double noiseFloor = std::max(2e-6, std::pow(10.0, profile.inputEnvironment.noiseFloorDbfs / 20.0));
    constexpr double halfSemitone = 1.029302236643492; // 2^(1/24)
    std::size_t first = 0;
    for (auto& note : notes) {
        const auto timeAt = [&](std::size_t i) {
            return static_cast<double>(frames[i].sample) / kAnalysisRate;
        };
        while (first < frames.size() && timeAt(first) < note.onsetSec)
            ++first;
        const double until = std::min(note.offsetSec, note.onsetSec + 0.36);
        double level = noiseFloor;
        for (auto i = first; i < frames.size() && timeAt(i) < until; ++i) {
            for (const auto& peak : frames[i].peaks)
                if (peak.hz >= note.pitchHz / halfSemitone && peak.hz <= note.pitchHz * halfSemitone)
                    level = std::max(level, peak.magnitude);
        }
        note.snrDb = 20.0 * std::log10(level / noiseFloor);
    }
    return notes;
}

std::string_view accelerator()
{
#if defined(__APPLE__)
    constexpr std::string_view name = "CoreMLExecutionProvider";
#elif defined(CHORALIM_ONNX_DIRECTML)
    constexpr std::string_view name = "DmlExecutionProvider";
#else
    constexpr std::string_view name;
#endif
    const auto providers = Ort::GetAvailableProviders();
    return std::ranges::find(providers, name) != providers.end() ? name : std::string_view{};
}

Ort::SessionOptions makeSessionOptions(bool accelerated)
{
    Ort::SessionOptions options;
    options.SetIntraOpNumThreads(2);
    options.SetExecutionMode(ORT_SEQUENTIAL).SetGraphOptimizationLevel(ORT_ENABLE_ALL);
    if (accelerated) {
        options.AddConfigEntry(kOrtSessionOptionsRecordEpGraphAssignmentInfo, "1");
#if defined(__APPLE__)
        // E5RT can print unbounded-shape diagnostics to stdout before falling
        // back, corrupting CLI JSON. Keep dynamic inputs on the CPU. The
        // bundled model uses fixed-size chunks and remains eligible for CoreML.
        options.AppendExecutionProvider("CoreML", {{"ModelFormat", "MLProgram"},
                                                 {"RequireStaticInputShapes", "1"}});
#elif defined(CHORALIM_ONNX_DIRECTML)
        options.DisableMemPattern();
        const void* api = nullptr;
        Ort::ThrowOnError(Ort::GetApi().GetExecutionProviderApi("DML", ORT_API_VERSION, &api));
        if (!api)
            throw Ort::Exception("DirectML provider API is unavailable", ORT_FAIL);
        Ort::ThrowOnError(static_cast<const OrtDmlApi*>(api)->SessionOptionsAppendExecutionProvider_DML(options, 0));
#endif
    }
    return options;
}

} // namespace
#endif

std::vector<NoteObservation> inferGuitarNotes(std::span<const FeatureFrame> frames,
                                              const GuitarProfile& profile,
                                              const std::filesystem::path& modelPath,
                                              std::string& provider, bool* usedStandardModel)
{
    provider.clear();
    if (usedStandardModel)
        *usedStandardModel = false;
#ifdef CHORALIM_ENABLE_ONNX
    if (modelPath.empty())
        throw std::invalid_argument("An ONNX model path is required for neural transcription");
    std::string error;
    if (!validateGuitarProfile(profile, &error))
        throw std::invalid_argument(error);
    for (std::size_t i = 0; i < frames.size(); ++i) {
        if (frames[i].sample < 0 || (i > 0 && frames[i].sample - frames[i - 1].sample != kAnalysisHop))
            throw std::invalid_argument("ONNX inference expects a nonnegative, hop-spaced feature timeline");
    }
    const auto conditioning = encodeProfile(profile);

    try {
        static const Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "Choralim");
        const auto acceleratedProvider = accelerator();
        std::string acceleratorError;
        if (!acceleratedProvider.empty()) {
            try {
                Ort::Session session(env, modelPath.c_str(), makeSessionOptions(true));
                auto notes = runModel(session, frames, profile, conditioning);
                const auto assignments = session.GetEpGraphAssignmentInfo();
                const auto usesAccelerator = std::ranges::any_of(assignments, [&](const auto& graph) {
                    return graph.GetEpName() == acceleratedProvider;
                });
                if (usedStandardModel)
                    *usedStandardModel = session.GetInputCount() == 1;
                provider = usesAccelerator ? acceleratedProvider : kCpuProvider;
                return notes;
            } catch (const Ort::Exception& e) {
                acceleratorError = std::string(acceleratedProvider) + " failed: " + e.what();
            }
        }
        try {
            Ort::Session session(env, modelPath.c_str(), makeSessionOptions(false));
            auto notes = runModel(session, frames, profile, conditioning);
            if (usedStandardModel)
                *usedStandardModel = session.GetInputCount() == 1;
            provider = kCpuProvider;
            return notes;
        } catch (const Ort::Exception& e) {
            if (acceleratorError.empty())
                throw;
            throw std::runtime_error(acceleratorError + "\nCPUExecutionProvider failed: " + e.what());
        }
    } catch (const Ort::Exception& e) {
        throw std::runtime_error(std::string("ONNX Runtime inference failed: ") + e.what());
    }
#else
    (void)frames;
    (void)profile;
    (void)modelPath;
    throw std::runtime_error("ONNX inference is unavailable. Rebuild with CHORALIM_ENABLE_ONNX=ON.");
#endif
}

} // namespace choralim::core
