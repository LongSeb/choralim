// SPDX-License-Identifier: GPL-3.0-or-later
#include "VideoAnalysis.h"
#include "TakeProject.h"

#import <AVFoundation/AVFoundation.h>
#import <Vision/Vision.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace choralim::app {
namespace {

[[noreturn]] void fail(const char* message, NSError* error)
{
    std::string detail(message);
    if (error != nil) {
        detail += " ";
        detail += error.localizedDescription.UTF8String;
        if (error.localizedFailureReason != nil) {
            detail += " ";
            detail += error.localizedFailureReason.UTF8String;
        }
    }
    throw std::runtime_error(detail);
}

// Synchronous metadata access is confined to a background worker for local
// files. This also works on macOS 13, the minimum deployment target.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
struct MovieReader {
    AVAssetReader* reader;
    AVAssetReaderTrackOutput* output;
    AVAssetTrack* track;
    double endSeconds;

    MovieReader(const juce::File& file, AVMediaType type, NSDictionary* settings)
    {
        if (!file.existsAsFile())
            throw std::runtime_error("The movie file could not be found.");
        NSString* path = [NSString stringWithUTF8String:file.getFullPathName().toRawUTF8()];
        auto* asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:path]
            options:@{ AVURLAssetPreferPreciseDurationAndTimingKey: @YES }];
        track = [asset tracksWithMediaType:type].firstObject;
        if (track == nil)
            throw std::runtime_error([type isEqualToString:AVMediaTypeAudio]
                ? "The movie has no readable audio track." : "The movie has no readable video track.");
        endSeconds = CMTimeGetSeconds(CMTimeRangeGetEnd(track.timeRange));
        if (!(std::isfinite(endSeconds) && endSeconds > 0))
            throw std::runtime_error("Cannot determine the movie track length.");

        NSError* error = nil;
        reader = [AVAssetReader assetReaderWithAsset:asset error:&error];
        if (reader == nil)
            fail("Could not open the movie.", error);
        // AVFoundation can raise NSInvalidArgumentException for a format it
        // cannot convert, even when the input file has a valid track.
        @try {
            output = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track outputSettings:settings];
        } @catch (NSException* exception) {
            throw std::runtime_error(exception.reason != nil ? exception.reason.UTF8String
                                                               : "Unsupported movie track format.");
        }
        output.alwaysCopiesSampleData = NO;
        if (output == nil || ![reader canAddOutput:output])
            throw std::runtime_error("The movie track format is unsupported.");
        [reader addOutput:output];
        if (![reader startReading])
            fail("Could not decode the movie. Try H.264 video with AAC audio.", reader.error);
    }

    // Map the track's display axes to EXIF orientation, including mirrored
    // phone videos. Vision returns landmarks in the resulting upright image.
    CGImagePropertyOrientation orientation() const
    {
        const auto t = track.preferredTransform;
        if (std::abs(t.a) > std::abs(t.b)) {
            if (t.a > 0)
                return t.d > 0 ? kCGImagePropertyOrientationUp : kCGImagePropertyOrientationDownMirrored;
            return t.d > 0 ? kCGImagePropertyOrientationUpMirrored : kCGImagePropertyOrientationDown;
        }
        if (t.b > 0)
            return t.c > 0 ? kCGImagePropertyOrientationLeftMirrored : kCGImagePropertyOrientationRight;
        return t.c > 0 ? kCGImagePropertyOrientationLeft : kCGImagePropertyOrientationRightMirrored;
    }

    auto next() const
    {
        using Sample = std::unique_ptr<std::remove_pointer_t<CMSampleBufferRef>, decltype(&CFRelease)>;
        Sample sample([output copyNextSampleBuffer], CFRelease);
        if (!sample && reader.status != AVAssetReaderStatusCompleted)
            fail("Could not decode the movie. Try H.264 video with AAC audio.", reader.error);
        return sample;
    }
};
#pragma clang diagnostic pop

core::FretHint handRegion(VNHumanHandPoseObservation* hand, NeckLine line, double aspect, double time)
{
    // Scale both axes to units of picture height before projecting onto the
    // neck. In units of nut-to-12 distance, fret 24 is at 1.5, the bridge at 2.
    const double dx = (line.x12 - line.x0) * aspect;
    const double dy = line.y12 - line.y0;
    const double lengthSquared = dx * dx + dy * dy;
    double weightedPosition = 0, weight = 0;
    int count = 0;
    for (auto joint : { VNHumanHandPoseObservationJointNameIndexTip,
                        VNHumanHandPoseObservationJointNameMiddleTip,
                        VNHumanHandPoseObservationJointNameRingTip,
                        VNHumanHandPoseObservationJointNameLittleTip }) {
        VNRecognizedPoint* tip = [hand recognizedPointForJointName:joint error:nil];
        if (tip == nil || tip.confidence < 0.25f)
            continue;
        const double x = (tip.location.x - line.x0) * aspect;
        const double y = 1.0 - tip.location.y - line.y0;
        const double along = (x * dx + y * dy) / lengthSquared;
        const double distance = std::abs(x * dy - y * dx) / lengthSquared;
        if (!(along >= -0.05 && along <= 1.55 && distance <= 0.22))
            continue;
        const double score = tip.confidence * (1.0 - 0.4 * distance / 0.22);
        weightedPosition += score * along;
        weight += score;
        ++count;
    }
    if (count < 2)
        return {};
    const double position = std::clamp(weightedPosition / weight, 0.0, 1.5);
    return { time, -12.0 * std::log2(1.0 - position / 2.0),
             std::min(1.0, weight / count) * (count == 2 ? 0.8 : 1.0) };
}

} // namespace

std::vector<core::FretHint> trackHands(const juce::File& file, NeckLine line,
                                        const std::atomic<bool>& cancel)
{
    @autoreleasepool {
        if (cancel.load())
            return {};
        const double length = std::hypot(line.x12 - line.x0, line.y12 - line.y0);
        if (!(length >= 0.01 && std::isfinite(length)))
            throw std::runtime_error("Mark two distinct positions for the nut and 12th fret.");
        MovieReader movie(file, AVMediaTypeVideo, @{
            (__bridge NSString*)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)
        });
        if (movie.endSeconds > TakeProject::kMaxDurationSeconds)
            throw std::runtime_error("Trim the movie to the maximum take length before tracking.");
        const auto orientation = movie.orientation();
        auto* request = [[VNDetectHumanHandPoseRequest alloc] init];
        request.maximumHandCount = 2;
        std::vector<core::FretHint> hints;
        double nextTime = 0;
        while (!cancel.load()) {
            @autoreleasepool {
                auto sample = movie.next();
                if (!sample)
                    break;
                const double time = CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(sample.get()));
                auto* image = CMSampleBufferGetImageBuffer(sample.get());
                if (image == nullptr || !std::isfinite(time) || time < 0 || time + 1e-6 < nextTime)
                    continue;
                if (time >= TakeProject::kMaxDurationSeconds)
                    throw std::runtime_error("Trim the movie to the maximum take length before tracking.");
                // Advance on the movie clock, without accumulating frame rounding.
                nextTime = (std::floor(time * 6.0 + 1e-5) + 1.0) / 6.0;
                double aspect = static_cast<double>(CVPixelBufferGetWidth(image))
                              / static_cast<double>(CVPixelBufferGetHeight(image));
                if (orientation >= kCGImagePropertyOrientationLeftMirrored)
                    aspect = 1.0 / aspect;
                auto* handler = [[VNImageRequestHandler alloc] initWithCVPixelBuffer:image
                                               orientation:orientation options:@{}];
                NSError* error = nil;
                if (![handler performRequests:@[request] error:&error])
                    fail("Vision could not analyze a movie frame.", error);
                core::FretHint best;
                for (VNHumanHandPoseObservation* hand in request.results) {
                    const auto hint = handRegion(hand, line, aspect, time);
                    if (hint.confidence > best.confidence)
                        best = hint;
                }
                if (best.confidence > 0)
                    hints.push_back(best);
            }
        }
        if (cancel.load()) {
            [movie.reader cancelReading];
            return {};
        }
        if (nextTime == 0)
            throw std::runtime_error("The movie contains no readable frames.");
        // An occlusion can make Vision briefly switch to the picking hand.
        // Discount isolated jumps only when both nearby measurements agree.
        for (std::size_t i = 1; i + 1 < hints.size(); ++i) {
            const auto& before = hints[i - 1];
            const auto& after = hints[i + 1];
            if (after.timeSec - before.timeSec <= 0.5 && std::abs(after.fret - before.fret) < 2.0
                && std::abs(hints[i].fret - before.fret) > 3.0 && std::abs(hints[i].fret - after.fret) > 3.0)
                hints[i].confidence *= 0.4;
        }
        return hints;
    }
}

std::vector<float> decodeMovieAudio(const juce::File& file, double targetRate, double maxSeconds)
{
    @autoreleasepool {
        if (!(targetRate >= TakeProject::kMinSampleRate && targetRate <= TakeProject::kMaxSampleRate
              && std::floor(targetRate) == targetRate))
            throw std::runtime_error("Choose a whole-number audio sample rate between 8 and 384 kHz.");
        if (!(maxSeconds > 0 && std::isfinite(maxSeconds)))
            throw std::runtime_error("Choose a positive, finite movie duration limit.");
        // AVAssetReader rejects output rates over 192 kHz. For faster audio
        // interfaces, expand the decoded mono signal in place after reading.
        const double decodeRate = std::min(targetRate, 192000.0);
        MovieReader movie(file, AVMediaTypeAudio, @{
            AVFormatIDKey: @(kAudioFormatLinearPCM), AVSampleRateKey: @(decodeRate),
            AVNumberOfChannelsKey: @1, AVLinearPCMBitDepthKey: @32,
            AVLinearPCMIsFloatKey: @YES, AVLinearPCMIsBigEndianKey: @NO,
            AVLinearPCMIsNonInterleaved: @NO
        });
        if (movie.endSeconds > std::min(maxSeconds, TakeProject::kMaxDurationSeconds))
            throw std::runtime_error("Movie audio exceeds the take limit. Trim the movie and try again.");
        // Some AAC decoders supply an extra partial packet beyond the edit.
        const auto limit = static_cast<std::size_t>(std::round(movie.endSeconds * decodeRate));
        const auto outputLimit = static_cast<std::size_t>(std::round(movie.endSeconds * targetRate));
        std::vector<float> mono;
        mono.reserve(outputLimit);
        for (;;) {
            @autoreleasepool {
                auto sample = movie.next();
                if (!sample)
                    break;
                const auto block = CMSampleBufferGetDataBuffer(sample.get());
                if (block == nullptr)
                    continue; // Empty edit. The next timestamp preserves the gap.
                const auto bytes = CMBlockBufferGetDataLength(block);
                const double start = std::round(
                    CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(sample.get())) * decodeRate);
                if (!std::isfinite(start) || start < 0 || bytes % sizeof(float) != 0)
                    throw std::runtime_error("Invalid PCM data or timestamp in the movie.");
                if (start >= static_cast<double>(limit) || bytes == 0)
                    continue;
                const auto offset = static_cast<std::size_t>(start);
                const auto frames = std::min(bytes / sizeof(float), limit - offset);
                if (offset + frames > mono.size())
                    mono.resize(offset + frames);
                if (CMBlockBufferCopyDataBytes(block, 0, frames * sizeof(float),
                                               mono.data() + offset) != kCMBlockBufferNoErr)
                    throw std::runtime_error("Could not copy the movie audio samples.");
            }
        }
        if (mono.empty())
            throw std::runtime_error("The movie contains no audio samples.");
        if (targetRate > decodeRate) {
            const auto last = mono.size() - 1;
            const auto size = std::round(static_cast<double>(mono.size()) * targetRate / decodeRate);
            mono.resize(std::min(outputLimit, static_cast<std::size_t>(size)));
            for (std::size_t i = mono.size(); i-- > 0;) {
                const double position = static_cast<double>(i) * decodeRate / targetRate;
                const auto left = std::min(last, static_cast<std::size_t>(position));
                mono[i] = std::lerp(mono[left], mono[std::min(left + 1, last)],
                                    static_cast<float>(position - static_cast<double>(left)));
            }
        }
        if (!std::ranges::all_of(mono, [](float value) { return std::isfinite(value); }))
            throw std::runtime_error("The movie contains invalid audio samples.");
        return mono;
    }
}

} // namespace choralim::app
