// SPDX-License-Identifier: Apache-2.0
//
// Acoustic calibration DSP analyzers:
//  * Noise-floor, DC offset, and 50/60 Hz mains hum profiler
//  * Phase-reassigned STFT partial tracker + SNR-weighted Huber IRLS Fletcher B
//    solver + pickup spatial comb-notch estimator + transient & decay profiler
#pragma once

#include <span>
#include <string>
#include <vector>

namespace choralim::core {

struct NoiseFloorAnalysis {
    float noiseFloorDbfs = -90.0f;
    float dcOffset = 0.0f;
    double mainsHumHz = 60.0;
    float mainsHumDbfs = -90.0f;
};

struct PartialMeasurement {
    int harmonicNumber = 1;
    double measuredHz = 0.0;
    double idealHz = 0.0;
    double centsStretch = 0.0;
    double amplitudeRelDb = 0.0;
    double snrDb = 0.0;
    double decayDbPerS = 0.0;
};

struct PluckAnalysisResult {
    bool valid = false;
    /// Empty when valid; otherwise one of:
    /// "clipping", "too_quiet", "out_of_tune", "low_clarity", "insufficient_partials"
    std::string rejectionReason;
    double f0Hz = 0.0;
    double centsFromTarget = 0.0;
    double fletcherB = 0.0;
    double logBStd = 0.2;
    double spectralTiltDbPerOct = -6.0;
    double spectralCentroidHz = 0.0;
    double attackHfRatioDb = -10.0;
    double attackRiseMs = 3.0;
    double estimatedPickupRatio = 0.14;
    std::string constructionInferred = "plain";
    float peakDb = -120.0f;
    float snrDb = 0.0f;
    std::vector<PartialMeasurement> partials;
};

class CalibrationAnalyzer {
public:
    static NoiseFloorAnalysis analyzeNoiseFloor(std::span<const float> samples, double sampleRate);

    /// Same high/low energy ratio as calibration, measured over the first
    /// 15 ms of an isolated attack. Input starts at the detected onset.
    static double analyzeAttackHfRatioDb(std::span<const float> attack, double sampleRate);

    static PluckAnalysisResult analyzePluck(
        std::span<const float> samples,
        double sampleRate,
        double targetF0Hz,
        float noiseFloorDbfs = -80.0f);
};

} // namespace choralim::core
