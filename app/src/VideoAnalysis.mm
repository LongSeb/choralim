// SPDX-License-Identifier: GPL-3.0-or-later
#include "VideoAnalysis.h"
#include "TakeProject.h"

#import <AVFoundation/AVFoundation.h>
#import <CoreImage/CoreImage.h>
#include "OpenAIHandReview.h"
#include "HandGeometry.h"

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
    std::size_t audioChannels = 1;

    MovieReader(const juce::File& file, AVMediaType type, NSDictionary* settings, double start = 0)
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

        if ([type isEqualToString:AVMediaTypeAudio] && [settings[AVNumberOfChannelsKey] intValue] == 2) {
            // Avoid upmixing a mono recording or manufacturing a stereo image
            // from the surround channels of a movie.
            auto format = (__bridge CMAudioFormatDescriptionRef)track.formatDescriptions.firstObject;
            const auto* stream = format ? CMAudioFormatDescriptionGetStreamBasicDescription(format) : nullptr;
            if (stream && stream->mChannelsPerFrame == 2) {
                audioChannels = 2;
            } else {
                NSMutableDictionary* mono = [settings mutableCopy];
                mono[AVNumberOfChannelsKey] = @1;
                settings = mono;
            }
        }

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
        if (start > 0) reader.timeRange = CMTimeRangeMake(CMTimeMakeWithSeconds(start,60000),kCMTimePositiveInfinity);
        if (![reader startReading])
            fail("Could not decode the movie. Try H.264 video with AAC audio.", reader.error);
    }

    // Map the track's display axes to EXIF orientation, including mirrored
    // phone videos.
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

struct Pixels {
    CIContext* context = [CIContext contextWithOptions:@{kCIContextCacheIntermediates: @NO}];
    std::vector<std::uint8_t> pixels;
    int width{}, height{};

    CIImage* read(CVPixelBufferRef buffer, CGImagePropertyOrientation orientation)
    {
        auto* upright = [[CIImage imageWithCVPixelBuffer:buffer] imageByApplyingOrientation:orientation];
        const auto size = upright.extent.size;
        const double scale = std::min(1.,1280./std::max(size.width,size.height));
        auto* image = [upright imageByApplyingTransform:CGAffineTransformMakeScale(scale,scale)];
        width = static_cast<int>(std::round(image.extent.size.width));
        height = static_cast<int>(std::round(image.extent.size.height));
        if (width < 2 || height < 2) throw std::runtime_error("Invalid video dimensions.");
        pixels.resize(static_cast<std::size_t>(width*height*4));
        [context render:image toBitmap:pixels.data() rowBytes:static_cast<size_t>(width*4)
                 bounds:CGRectMake(image.extent.origin.x,image.extent.origin.y,width,height)
                 format:kCIFormatBGRA8 colorSpace:context.workingColorSpace];
        return image;
    }

    std::string jpeg(CIImage* image)
    {
        auto color = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        NSData* bytes = [context JPEGRepresentationOfImage:image colorSpace:color options:@{}];
        CGColorSpaceRelease(color);
        return bytes.length ? [bytes base64EncodedStringWithOptions:0].UTF8String : "";
    }
};

#ifdef CHORALIM_ENABLE_ONNX
void trackFrame(TrackingResult& result, const Pixels& image, const NeckLine& neck,
                const NeckMotion& tracker, HandModel& model, double time, int strings)
{
    const auto w = image.width, h = image.height;
    const auto* pixels = image.pixels.data();
    const auto motion = tracker.estimate(pixels,w,h,w*4);
    const auto dx = neck.x12-neck.x0, dy = neck.y12-neck.y0;
    const double span = std::hypot(dx*w,dy*h);
    const double margin = std::clamp(.4*span, .11*h, .25*h);
    const auto roi = [&](double a, double b, int dimension, bool start) {
        const auto p = start ? std::min(a,b)-margin/dimension : std::max(a,b)+margin/dimension;
        return static_cast<float>(std::clamp(p,0.,1.));
    };
    model.setNeckAxis(static_cast<float>(dx),static_cast<float>(dy));
    const auto x0 = roi(neck.x0,neck.x0+1.25*dx,w,true), y0 = roi(neck.y0,neck.y0+1.25*dy,h,true);
    const auto x1 = roi(neck.x0,neck.x0+1.25*dx,w,false), y1 = roi(neck.y0,neck.y0+1.25*dy,h,false);
    HandFrame best{};
    double bestScore = 0;
    const auto consider = [&](const HandPose& pose, bool recovery) {
        if (recovery && (pose.ambiguous || pose.confidence < .8f)) return;
        core::FretHint hint{time,0,pose.confidence};
        int count = 0;
        for (std::size_t i=0; i<4; ++i) {
            auto contact = projectTip(neck,pose.points[8+4*i],w,h,motion,strings);
            if (contact.confidence == 0) continue;
            if (pose.ambiguous) {
                contact.confidence *= .70;
                contact.stringConfidence = 0;
                contact.stringNumber = 0;
            }
            hint.contacts[i] = contact;
            hint.fret += contact.fret;
            ++count;
        }
        if (count == 0 || (recovery && count < 2)) return;
        hint.fret /= count;
        // Without image registration, a moved neck makes precise contacts unsafe.
        if (neck.mapped && motion.confidence == 0) hint.confidence *= .48;
        const auto score = hint.confidence*(1+count*.25);
        if (score > bestScore) {
            best = {pose,hint};
            bestScore = score;
        }
    };
    for (const auto& pose : model.detect(pixels,w,h,w*4,x0,y0,x1,y1))
        consider(pose, false);
    if (bestScore == 0 && neck.mapped && motion.confidence > 0)
        for (const auto& pose : model.rescan(pixels,w,h,w*4,x0,y0,x1,y1))
            consider(pose, true);
    if (bestScore > 0) result.frames.push_back(best);
}
#endif

// Replace nearby geometric estimates with the actual reviewed observations.
// Never propagate a contact through a change of hand position or a long gap.
void fuse(TrackingResult& result, std::vector<core::FretHint> reviews)
{
    std::ranges::sort(reviews, {}, &core::FretHint::timeSec);
    result.hints = reviews;
    for (auto& frame : result.frames) {
        const double t = frame.hint.timeSec;
        auto it = std::ranges::lower_bound(reviews,t,{},&core::FretHint::timeSec);
        if (it != reviews.begin() && (it == reviews.end() || t-(it-1)->timeSec < it->timeSec-t)) --it;
        if (it != reviews.end() && std::abs(it->timeSec-t) <= .09) {
            frame.hint = *it;
            frame.hint.timeSec = t;
        } else if (frame.hint.confidence >= .5) {
            result.hints.push_back(frame.hint);
        }
    }
    std::ranges::sort(result.hints,{},&core::FretHint::timeSec);
}
} // namespace

TrackingResult analyzeHands(const juce::File& file, const std::optional<NeckLine>& line,
                            const std::atomic<bool>& cancel, int strings, bool sendFrames,
                            std::vector<core::FretHint> annotations, const std::vector<double>& attacks)
{
    @autoreleasepool {
        if (cancel.load()) return {};
        const auto settings = @{(__bridge NSString*)kCVPixelBufferPixelFormatTypeKey:
                                  @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)};
        MovieReader movie(file,AVMediaTypeVideo,settings);
        if (movie.endSeconds > TakeProject::kMaxDurationSeconds)
            throw std::runtime_error("Trim the movie to the maximum take length before tracking.");
        const auto orientation = movie.orientation();
        TrackingResult result;
        Pixels image;
        bool local = false;
#ifdef CHORALIM_ENABLE_ONNX
        std::unique_ptr<HandModel> model;
        NeckMotion tracker;
        if (line) {
#ifdef CHORALIM_VIDEO_PROBE
            const auto folder = juce::File::getCurrentWorkingDirectory().getChildFile("models/hands");
#else
            const auto folder = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                .getParentDirectory().getSiblingFile("Resources").getChildFile("hands");
#endif
            try {
                model = std::make_unique<HandModel>(folder.getFullPathName().toStdString());
                local = true;
            } catch (const std::exception&) {
                result.review = "Local tracking model unavailable. ";
            }
            if (line->mapped && local) {
                MovieReader reference(file,AVMediaTypeVideo,settings,std::min(line->timeSec,movie.endSeconds*.9999));
                if (auto sample = reference.next()) {
                    if (auto buffer = CMSampleBufferGetImageBuffer(sample.get())) {
                        image.read(buffer,orientation);
                        const auto [a,b,c,d] = line->points;
                        const auto span = [&](HandPoint p, HandPoint q) {
                            return std::hypot((p.x-q.x)*image.width,(p.y-q.y)*image.height);
                        };
                        tracker.setReference(image.pixels.data(),image.width,image.height,image.width*4,
                            (a.x+b.x)/2,(a.y+b.y)/2,(c.x+d.x)/2,(c.y+d.y)/2,(span(a,b)+span(c,d))/2);
                    }
                }
            }
        }
#endif
        std::vector<ReviewFrame> frames;
        const auto count = std::min<std::size_t>(32, attacks.size());
        double nextTime = 0;
        while ((local || sendFrames) && !cancel.load()) {
            @autoreleasepool {
                auto sample = movie.next();
                if (!sample) break;
                const double t = CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(sample.get()));
                auto buffer = CMSampleBufferGetImageBuffer(sample.get());
                if (!buffer || !std::isfinite(t) || t+1e-6 < nextTime || t < 0) continue;
                if (t >= TakeProject::kMaxDurationSeconds) break;
                const bool review = sendFrames && frames.size() < count && t >= attacks[frames.size()];
                if (!local && !review) continue;
                nextTime = (std::floor(t*15+1e-5)+1)/15;
                auto* upright = image.read(buffer,orientation);
                if (review) {
                    auto encoded = image.jpeg(upright);
                    if (!encoded.empty()) frames.push_back({t,std::move(encoded)});
                }
#ifdef CHORALIM_ENABLE_ONNX
                if (local) trackFrame(result,image,*line,tracker,*model,t,strings);
#endif
            }
        }
        if (cancel.load()) {
            [movie.reader cancelReading];
            return {};
        }
        if (sendFrames) {
            std::string geometry = std::to_string(strings)+" strings. Normalized x right y down from top left. ";
            if (line) {
                auto map = neckData(*line);
                map.getDynamicObject()->removeProperty("timeSec");
                geometry += "x0,y0 nut and x12,y12 twelfth fret. Points high then low string at firstFret, "
                            "then high and low at lastFret. Optional wires are normalized longitudinal positions from firstFret (0) "
                            "through lastFret (1), inclusive, before perspective projection. Allow for motion. "+juce::JSON::toString(map,true).toStdString();
            }
            try {
                if (frames.empty()) throw std::runtime_error("No frames available for OpenAI review.");
                annotations = reviewHands(frames,geometry,cancel);
                result.review += "OpenAI reviewed "+std::to_string(frames.size())+" frames. "+
                    std::to_string(annotations.size())+" with contacts.";
            } catch (const std::runtime_error& e) {
                result.review += e.what();
            }
        } else if (!annotations.empty()) {
            result.review += "Local review loaded for "+std::to_string(annotations.size())+" frames.";
        }
        if (cancel.load()) return {};
        fuse(result,std::move(annotations));
        return result;
    }
}

std::vector<core::FretHint> trackHands(const juce::File& file, NeckLine line,
                                        const std::atomic<bool>& cancel)
{
    return analyzeHands(file,line,cancel,6,false).hints;
}

DecodedAudio decodeMovieAudio(const juce::File& file, double targetRate, double maxSeconds, bool keepSide)
{
    @autoreleasepool {
        if (!(targetRate >= TakeProject::kMinSampleRate && targetRate <= TakeProject::kMaxSampleRate
              && std::floor(targetRate) == targetRate))
            throw std::runtime_error("Choose a whole-number audio sample rate between 8 and 384 kHz.");
        if (!(maxSeconds > 0 && std::isfinite(maxSeconds)))
            throw std::runtime_error("Choose a positive, finite movie duration limit.");
        // AVAssetReader rejects output rates over 192 kHz. For faster audio
        // interfaces, expand the decoded planes in place after reading.
        const double decodeRate = std::min(targetRate, 192000.0);
        MovieReader movie(file, AVMediaTypeAudio, @{
            AVFormatIDKey: @(kAudioFormatLinearPCM), AVSampleRateKey: @(decodeRate),
            AVNumberOfChannelsKey: @(keepSide ? 2 : 1), AVLinearPCMBitDepthKey: @32,
            AVLinearPCMIsFloatKey: @YES, AVLinearPCMIsBigEndianKey: @NO,
            AVLinearPCMIsNonInterleaved: @NO
        });
        if (movie.endSeconds > std::min(maxSeconds, TakeProject::kMaxDurationSeconds))
            throw std::runtime_error("Movie audio exceeds the take limit. Trim the movie and try again.");
        // Some AAC decoders supply an extra partial packet beyond the edit.
        const auto limit = static_cast<std::size_t>(std::round(movie.endSeconds * decodeRate));
        const auto outputLimit = static_cast<std::size_t>(std::round(movie.endSeconds * targetRate));
        const auto frameBytes = movie.audioChannels * sizeof(float);
        if (outputLimit > TakeSet::kMaxTotalAudioBytes / frameBytes)
            throw std::runtime_error("Movie audio exceeds the take limit. Trim the movie and try again.");
        DecodedAudio audio;
        auto& mono = audio.mono;
        mono.reserve(outputLimit);
        if (movie.audioChannels == 2)
            audio.side.reserve(outputLimit);
        std::array<float, 8192> stereo;
        for (;;) {
            @autoreleasepool {
                auto sample = movie.next();
                if (!sample)
                    break;
                const CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample.get());
                if (block == nullptr)
                    continue; // Empty edit. The next timestamp preserves the gap.
                const auto bytes = CMBlockBufferGetDataLength(block);
                const double start = std::round(
                    CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(sample.get())) * decodeRate);
                const CMFormatDescriptionRef format = CMSampleBufferGetFormatDescription(sample.get());
                const auto* stream = format ? CMAudioFormatDescriptionGetStreamBasicDescription(format) : nullptr;
                if (!std::isfinite(start) || start < 0 || bytes % frameBytes != 0 ||
                    !stream || stream->mChannelsPerFrame != movie.audioChannels || stream->mBytesPerFrame != frameBytes)
                    throw std::runtime_error("Invalid PCM data or timestamp in the movie.");
                if (start >= static_cast<double>(limit) || bytes == 0)
                    continue;
                const auto offset = static_cast<std::size_t>(start);
                const auto frames = std::min(bytes / frameBytes, limit - offset);
                if (offset + frames > mono.size()) {
                    mono.resize(offset + frames);
                    if (movie.audioChannels == 2)
                        audio.side.resize(mono.size());
                }
                if (movie.audioChannels == 1) {
                    if (CMBlockBufferCopyDataBytes(block, 0, frames * frameBytes,
                                                   mono.data() + offset) != kCMBlockBufferNoErr)
                        throw std::runtime_error("Could not copy the movie audio samples.");
                    continue;
                }
                for (std::size_t pos = 0; pos < frames; ) {
                    const auto count = std::min(frames - pos, stereo.size() / 2);
                    if (CMBlockBufferCopyDataBytes(block, pos * frameBytes, count * frameBytes,
                                                   stereo.data()) != kCMBlockBufferNoErr)
                        throw std::runtime_error("Could not copy the movie audio samples.");
                    for (std::size_t i = 0; i < count; ++i) {
                        const auto left = 0.5f * stereo[2 * i], right = 0.5f * stereo[2 * i + 1];
                        mono[offset + pos + i] = left + right;
                        audio.side[offset + pos + i] = left - right;
                    }
                    pos += count;
                }
            }
        }
        if (mono.empty())
            throw std::runtime_error("The movie contains no audio samples.");
        for (auto* plane : {&mono, &audio.side}) {
            if (plane->empty())
                continue;
            if (targetRate > decodeRate) {
                const auto last = plane->size() - 1;
                const auto size = std::round(static_cast<double>(plane->size()) * targetRate / decodeRate);
                plane->resize(std::min(outputLimit, static_cast<std::size_t>(size)));
                for (std::size_t i = plane->size(); i-- > 0;) {
                    const double position = static_cast<double>(i) * decodeRate / targetRate;
                    const auto left = std::min(last, static_cast<std::size_t>(position));
                    (*plane)[i] = std::lerp((*plane)[left], (*plane)[std::min(left + 1, last)],
                                            static_cast<float>(position - static_cast<double>(left)));
                }
            }
            if (!std::ranges::all_of(*plane, [](float value) { return std::isfinite(value); }))
                throw std::runtime_error("The movie contains invalid audio samples.");
        }
        return audio;
    }
}

} // namespace choralim::app
