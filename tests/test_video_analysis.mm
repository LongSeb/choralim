// SPDX-License-Identifier: GPL-3.0-or-later
// LocalReview.cpp is linked in this target. No network, microphone or camera.
#import <AVFoundation/AVFoundation.h>

#include "StudioCamera.h"
#include "VideoAnalysis.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <juce_audio_formats/juce_audio_formats.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <type_traits>

namespace ca = choralim::app;
namespace fs = std::filesystem;

namespace {
// A short, silent, portrait-oriented movie with a separate frame at 30 Hz
// between each pair of frames the hand tracker should sample at 15 Hz.
void writeBlankMovie(const juce::File& file, int lastFrame = 5,
                     CGAffineTransform transform = CGAffineTransformMake(0, 1, -1, 0, 120, 0))
{
    auto* path = [NSString stringWithUTF8String:file.getFullPathName().toRawUTF8()];
    NSError* error = nil;
    auto* writer = [AVAssetWriter assetWriterWithURL:[NSURL fileURLWithPath:path]
                                           fileType:AVFileTypeQuickTimeMovie error:&error];
    REQUIRE(writer != nil);
    auto* input = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo
        outputSettings:@{AVVideoCodecKey:AVVideoCodecTypeJPEG, AVVideoWidthKey:@160, AVVideoHeightKey:@120}];
    input.transform = transform;
    auto* adaptor = [AVAssetWriterInputPixelBufferAdaptor assetWriterInputPixelBufferAdaptorWithAssetWriterInput:input
        sourcePixelBufferAttributes:@{(__bridge NSString*)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_32BGRA),
                                      (__bridge NSString*)kCVPixelBufferWidthKey:@160,
                                      (__bridge NSString*)kCVPixelBufferHeightKey:@120}];
    REQUIRE([writer canAddInput:input]);
    [writer addInput:input];
    REQUIRE([writer startWriting]);
    [writer startSessionAtSourceTime:kCMTimeZero];
    CVPixelBufferRef raw = nullptr;
    REQUIRE(CVPixelBufferPoolCreatePixelBuffer(nullptr, adaptor.pixelBufferPool, &raw) == kCVReturnSuccess);
    std::unique_ptr<std::remove_pointer_t<CVPixelBufferRef>, decltype(&CVPixelBufferRelease)> frame(raw, CVPixelBufferRelease);
    REQUIRE(CVPixelBufferLockBaseAddress(raw, 0) == kCVReturnSuccess);
    std::memset(CVPixelBufferGetBaseAddress(raw), 0xff, CVPixelBufferGetBytesPerRow(raw) * CVPixelBufferGetHeight(raw));
    CVPixelBufferUnlockBaseAddress(raw, 0);
    for (int index : {0, 1, 2, 3, 4, lastFrame}) {
        for (int n = 0; n < 500 && !input.readyForMoreMediaData; ++n)
            [NSThread sleepForTimeInterval:.01];
        REQUIRE(input.readyForMoreMediaData);
        REQUIRE([adaptor appendPixelBuffer:raw withPresentationTime:CMTimeMake(index, 30)]);
    }
    [input markAsFinished];
    auto done = dispatch_semaphore_create(0);
    [writer finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(done); }];
    REQUIRE(dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC)) == 0);
    REQUIRE(writer.status == AVAssetWriterStatusCompleted);
}

// PCM impulses exercise AVAssetReader's audio-track path without a codec
// dependency or lossy compression changing the channel amplitudes.
void writePcm(const juce::File& file, int channels)
{
    juce::AudioBuffer<float> data(channels, 4800);
    data.clear();
    data.setSample(0, 17, .5f);
    for (int i = 2400; i < 2448; ++i) data.setSample(0, i, .375f);
    if (channels == 2) data.setSample(1, 4777, -.25f);
    std::unique_ptr<juce::OutputStream> output = file.createOutputStream();
    REQUIRE(output != nullptr);
    const auto options = juce::AudioFormatWriterOptions{}.withNumChannels(channels)
        .withSampleRate(48000).withBitsPerSample(16);
    juce::WavAudioFormat wav;
    auto writer = wav.createWriterFor(output, options);
    REQUIRE(writer != nullptr);
    REQUIRE(writer->writeFromAudioSampleBuffer(data, 0, data.getNumSamples()));
}

#ifdef CHORALIM_ENABLE_ONNX
// The probe finds models relative to the working directory. Restore it even
// when a failing assertion unwinds a section, including direct Catch2 runs.
struct ProbeRoot {
    fs::path previous = fs::current_path();
    explicit ProbeRoot(const fs::path& root) { fs::current_path(root); }
    ~ProbeRoot() { std::error_code ec; fs::current_path(previous, ec); }
};
const fs::path repository = fs::path(__FILE__).parent_path().parent_path();

// Two constant ONNX graphs make palm/landmark postprocessing testable without
// storing photographs or pinning predictions to a particular training run.
// Only the input shape and output tensors are needed. Encode these few fields
// of ModelProto directly to avoid a protobuf or Python dependency in CTest.
std::string varint(std::size_t value)
{
    std::string bytes;
    while (value >= 128) {
        bytes += static_cast<char>((value & 127) | 128);
        value >>= 7;
    }
    return bytes + static_cast<char>(value);
}

std::string field(unsigned tag, const std::string& value)
{
    return varint(tag * 8 + 2) + varint(value.size()) + value;
}

std::string integer(unsigned tag, std::size_t value)
{
    return varint(tag * 8) + varint(value);
}

void constantNetwork(const fs::path& path, std::size_t side,
                     const std::vector<float>& values, const std::vector<float>& scores)
{
    auto tensor = [](const std::string& name, std::initializer_list<std::size_t> dims) {
        std::string shape;
        for (auto size : dims) shape += field(1, integer(1, size));
        const auto type = integer(1, 1) + field(2, shape); // FLOAT and TensorShapeProto
        return field(1, name) + field(2, field(1, type));
    };
    auto graph = field(2, "pose-fixture") + field(11, tensor("input_1", {1, side, side, 3}));
    auto output = [&](const std::string& name, const std::vector<float>& data) {
        const std::string bytes(reinterpret_cast<const char*>(data.data()), data.size() * sizeof(float));
        const auto initializer = integer(1, data.size()) + integer(2, 1) + field(8, name) + field(9, bytes);
        graph += field(5, initializer) + field(12, tensor(name, {data.size()}));
    };
    output("Identity", values);
    output("Identity_1", scores);
    const auto model = integer(1, 8) + field(7, graph) + field(8, integer(2, 17)); // IR 8, opset 17
    REQUIRE(juce::File(path.string()).replaceWithData(model.data(), model.size()));
}

void writePoseModels(const fs::path& folder)
{
    fs::create_directories(folder);
    std::vector<float> boxes(2016 * 18), logits(2016, -10);
    // Overlapping anchors at the centre of the 24x24 feature map must merge.
    for (int anchor : {600, 601}) {
        logits[anchor] = 5;
        auto* box = boxes.data() + anchor * 18;
        box[0] = box[1] = -4;
        box[2] = box[3] = 32;
        for (int i = 0; i < 7; ++i) {
            box[4 + 2 * i] = -4;
            box[5 + 2 * i] = i == 0 ? 22 : -8;
        }
    }
    constantNetwork(folder / "palm_detection_mediapipe_2023feb.onnx", 192, boxes, logits);
    std::vector<float> joints(63);
    for (int i = 0; i < 21; ++i) {
        joints[i * 3] = i < 5 ? 112 : 73 + 26 * ((i - 5) / 4);
        joints[i * 3 + 1] = i < 5 ? 172 : 110 + 9 * ((20 - i) % 4);
    }
    constantNetwork(folder / "handpose_estimation_mediapipe_2023feb.onnx", 224, joints, {.95f});
}
#endif
} // namespace

TEST_CASE("Movie input validates limits before opening the file and honors cancellation", "[video]")
{
    @autoreleasepool {
        const juce::TemporaryFile empty(".mov");
        const auto& file = empty.getFile();
        for (double rate : {7999., 44100.25, 384001., std::numeric_limits<double>::quiet_NaN()})
            CHECK_THROWS_WITH(ca::decodeMovieAudio(file, rate, 1), "Choose a whole-number audio sample rate between 8 and 384 kHz.");
        for (double limit : {0., -1., std::numeric_limits<double>::infinity()})
            CHECK_THROWS_WITH(ca::decodeMovieAudio(file, 48000, limit), "Choose a positive, finite movie duration limit.");
        CHECK_THROWS_WITH(ca::decodeMovieAudio(file, 48000, 1), "The movie file could not be found.");
        std::atomic<bool> cancel{true};
        CHECK(ca::trackHands(file, {}, cancel).empty());
        cancel = false;
        CHECK_THROWS_WITH(ca::trackHands(file, {}, cancel), "The movie file could not be found.");
        REQUIRE(file.replaceWithText("invalid MOV"));
        CHECK_THROWS_WITH(ca::trackHands(file, {}, cancel), "The movie has no readable video track.");
        CHECK_THROWS_WITH(ca::decodeMovieAudio(file, 48000, 1), "The movie has no readable audio track.");
    }
}

TEST_CASE("Movie PCM decoding keeps side information only for stereo and honors the rate", "[video]")
{
    @autoreleasepool {
        for (int channels : {1, 2}) {
            CAPTURE(channels);
            const juce::TemporaryFile temp(".wav");
            const auto& file = temp.getFile();
            writePcm(file, channels);
            CHECK_THROWS_WITH(ca::decodeMovieAudio(file, 48000, .09),
                              "Movie audio exceeds the take limit. Trim the movie and try again.");
            const auto audio = ca::decodeMovieAudio(file, 48000, 1, true);
            REQUIRE(audio.mono.size() == 4800);
            if (channels == 2) {
                REQUIRE(audio.side.size() == audio.mono.size());
                CHECK(std::abs(audio.mono[17] + audio.side[17] - .5f) < .0001f);
                CHECK(audio.mono[17] == audio.side[17]);
                CHECK(std::abs(audio.mono[4777] - audio.side[4777] + .25f) < .0001f);
                CHECK(audio.mono[4777] == -audio.side[4777]);
            } else {
                CHECK(audio.side.empty());
                CHECK(std::abs(audio.mono[17] - .5f) < .0001f);
            }
            for (int rate : {8000, 44100, 96000, 384000}) {
                CAPTURE(rate);
                const auto mono = ca::decodeMovieAudio(file, rate, 1);
                // AVAssetReader may trim its sample-rate converter's filter
                // priming at either edge. The central pulse must stay in sync.
                REQUIRE(mono.size() <= static_cast<std::size_t>(rate / 10));
                REQUIRE(mono.size() >= static_cast<std::size_t>(rate * .097));
                CHECK(std::ranges::all_of(mono, [](float x) { return std::isfinite(x); }));
                auto middle = mono.begin() + rate / 20;
                CHECK(*std::max_element(middle - rate / 500, middle + rate / 500) > .10f);
            }
        }
    }
}

TEST_CASE("Silent movie analysis sorts local reviews and keeps them when online review is disabled", "[video]")
{
    @autoreleasepool {
        const juce::TemporaryFile movie(".mov");
        const auto& file = movie.getFile();
        writeBlankMovie(file);
        CHECK_THROWS_WITH(ca::decodeMovieAudio(file, 48000, 1), "The movie has no readable audio track.");
        const std::atomic<bool> cancel{false};
        const std::vector<choralim::core::FretHint> labels{{.1, 5, .9}, {0, 3, .8}};
        auto local = ca::analyzeHands(file, {}, cancel, 6, false, labels);
        CHECK(local.frames.empty());
        CHECK(local.review == "Local review loaded for 2 frames.");
        REQUIRE(local.hints.size() == 2);
        CHECK(local.hints.front().timeSec == 0);
        CHECK(local.hints.front().fret == 3);
        CHECK(local.hints.back().timeSec == .1);
        CHECK(local.hints.back().fret == 5);
        const auto noFrames = ca::analyzeHands(file, {}, cancel, 6, true, {}, {3.});
        CHECK(noFrames.review == "No frames available for OpenAI review.");
        const auto offline = ca::analyzeHands(file, {}, cancel, 6, true, labels, {0., .05, .1});
        CHECK(offline.review == "Online review is disabled in this build.");
        REQUIRE(offline.hints.size() == 2);
        CHECK(offline.hints.front().confidence == .8);
    }
}

TEST_CASE("A movie ending beyond the take limit is rejected before decoding frames", "[video]")
{
    @autoreleasepool {
        const juce::TemporaryFile movie(".mov");
        writeBlankMovie(movie.getFile(), 301 * 30);
        CHECK_THROWS_WITH(ca::trackHands(movie.getFile(), {}, std::atomic<bool>{false}),
                          "Trim the movie to the maximum take length before tracking.");
    }
}

TEST_CASE("Camera start fails before requesting access in a process without a usage description", "[video]")
{
    @autoreleasepool {
        REQUIRE([NSBundle.mainBundle objectForInfoDictionaryKey:@"NSCameraUsageDescription"] == nil);
        ca::StudioCamera camera;
        CHECK_THROWS_WITH(camera.enable(), "This build has no camera permission description.");
        CHECK_FALSE(camera.ready());
        CHECK_FALSE(camera.writing());
    }
}

#ifdef CHORALIM_ENABLE_ONNX
TEST_CASE("Bundled palm detector rejects malformed images and returns no hand on padded blank frames", "[video]")
{
    ca::HandModel model(repository / "models/hands");
    constexpr int width = 161, height = 120, stride = 672;
    const std::vector<std::uint8_t> white(stride * height, 255);
    const auto* pixels = white.data();
    CHECK_THROWS_AS(model.detect(nullptr, width, height, stride), std::invalid_argument);
    CHECK_THROWS_AS(model.detect(pixels, width, height, width * 4 - 1), std::invalid_argument);
    CHECK_THROWS_AS(model.detect(pixels, 1, height, stride), std::invalid_argument);
    CHECK_THROWS_AS(model.detect(pixels, width, height, stride, .5f, 0, .5f, 1), std::invalid_argument);
    model.setNeckAxis(-1, .1f);
    CHECK(model.detect(pixels, width, height, stride, -1, 0, 2, 1).empty());
    CHECK(model.rescan(pixels, width, height, stride, 0, .2f, 1, .7f).empty());
    model.reset();
    model.setNeckAxis(0, std::numeric_limits<float>::quiet_NaN());
    CHECK(model.rescan(pixels, width, height, stride, .3f, 0, .6f, 1).empty());
}

TEST_CASE("Mapped video analysis falls back to annotations if hand models are absent", "[video]")
{
    @autoreleasepool {
        const juce::TemporaryFile movie(".mov");
        const auto& file = movie.getFile();
        writeBlankMovie(file);
        ca::NeckLine neck{.1, .5, .8, .5};
        neck.mapped = true;
        neck.points = {{{.1f,.6f}, {.1f,.4f}, {.8f,.6f}, {.8f,.4f}}};
        neck.timeSec = .06;
        const std::atomic<bool> cancel{false};
        {
            ProbeRoot root(repository);
            const auto result = ca::analyzeHands(file, neck, cancel, 7, false);
            CHECK(result.review.empty());
            CHECK(result.hints.empty());
            CHECK(result.frames.empty());
            CHECK(ca::trackHands(file, neck, cancel).empty());
        }
        {
            juce::TemporaryFile empty;
            REQUIRE(empty.getFile().createDirectory().wasOk());
            ProbeRoot root(empty.getFile().getFullPathName().toStdString());
            auto result = ca::analyzeHands(file, neck, cancel, 7, false, {{.12, 7, .92}});
            CHECK(result.review.starts_with("Local tracking model unavailable."));
            REQUIRE(result.hints.size() == 1);
            CHECK(result.hints.front().fret == 7);
        }
    }
}

TEST_CASE("A landmark model with the wrong output shape fails without indexing its data", "[video]")
{
    juce::TemporaryFile temp;
    const fs::path folder(temp.getFile().getFullPathName().toStdString());
    writePoseModels(folder);
    constantNetwork(folder / "handpose_estimation_mediapipe_2023feb.onnx", 224, {112, 112, 0}, {.9f});
    ca::HandModel model(folder);
    const std::vector<std::uint8_t> frame(160 * 120 * 4);
    CHECK_THROWS_WITH(model.detect(frame.data(), 160, 120, 640), "Incompatible MediaPipe model outputs.");
}

TEST_CASE("Landmarks normalize rotated crops and flag an ambiguous digit order", "[video]")
{
    juce::TemporaryFile temp;
    const fs::path folder(temp.getFile().getFullPathName().toStdString());
    writePoseModels(folder);
    ca::HandModel model(folder);
    const std::vector<std::uint8_t> frame(160 * 120 * 4);
    model.setNeckAxis(1, 0);
    const auto detected = model.detect(frame.data(), 160, 120, 640);
    REQUIRE(detected.size() == 1);
    const auto& pose = detected.front();
    CHECK_FALSE(pose.ambiguous);
    CHECK(pose.confidence == .95f);
    CHECK(pose.points[8].x < .5f);
    CHECK(pose.points[20].x > .5f);
    CHECK(pose.points[0].y > pose.points[8].y);
    const auto recovered = model.rescan(frame.data(), 160, 120, 640, 0, 0, 1, 1);
    CHECK(recovered.size() == 2);
    CHECK(model.detect(frame.data(), 160, 120, 640).size() == 1);
    model.reset();
    model.setNeckAxis(-1, 0);
    const auto reversed = model.detect(frame.data(), 160, 120, 640);
    REQUIRE(reversed.size() == 1);
    CHECK(reversed.front().ambiguous);
    CHECK(reversed.front().points[8].x == pose.points[20].x);
    CHECK(reversed.front().points[20].x == pose.points[8].x);
}

TEST_CASE("Hand review overrides nearby contacts without moving frame timestamps", "[video]")
{
    @autoreleasepool {
        juce::TemporaryFile temp;
        const fs::path root(temp.getFile().getFullPathName().toStdString());
        writePoseModels(root / "models/hands");
        ProbeRoot scope(root);
        const juce::TemporaryFile movie(".mov");
        writeBlankMovie(movie.getFile());
        const ca::NeckLine neck{.1, .5, .8, .5};
        const std::atomic<bool> cancel{false};
        const auto result = ca::analyzeHands(movie.getFile(), neck, cancel, 6, false, {{.01, 14, .99}});
        REQUIRE(result.frames.size() == 3);
        REQUIRE(result.hints.size() == 2);
        CHECK(result.hints.front().timeSec == .01);
        CHECK(result.frames[0].hint.timeSec == 0);
        CHECK(result.frames[0].hint.fret == 14);
        CHECK(result.frames[1].hint.fret == 14);
        CHECK(std::abs(result.frames[1].hint.timeSec - 1. / 15) < 1e-6);
        CHECK(std::abs(result.frames[2].hint.timeSec - 2. / 15) < 1e-6);
        CHECK(result.frames[2].hint.fret < 12);
        CHECK(result.frames[2].hint.contacts[0].confidence > 0);
        CHECK(result.hints.back().timeSec == result.frames[2].hint.timeSec);

        // A blank frame has no registration features. An apparent reversed
        // digit order must also remove string assignments from the overlay.
        ca::NeckLine mirrored{.9, .5, .2, .5};
        mirrored.points = {{{.9f,.6f}, {.9f,.4f}, {.2f,.6f}, {.2f,.4f}}};
        mirrored.mapped = true;
        const auto uncertain = ca::analyzeHands(movie.getFile(), mirrored, cancel, 6, true, {}, {0.});
        CHECK(uncertain.review == "Online review is disabled in this build.");
        CHECK(uncertain.hints.empty());
        REQUIRE_FALSE(uncertain.frames.empty());
        const auto& first = uncertain.frames.front();
        CHECK(first.pose.ambiguous);
        CHECK(first.hint.confidence < .5);
        CHECK(first.hint.contacts[0].confidence > 0);
        CHECK(first.hint.contacts[0].stringNumber == 0);
        CHECK(first.hint.contacts[0].stringConfidence == 0);
    }
}
#endif

// Share a real silent MOV and, on ONNX builds, deterministic landmark weights
// with the C++ media bridge tests. Neither file outlives the supplied callback.
namespace choralim::tests {
void withSilentMovie(const std::function<void(const juce::File&)>& inspect)
{
    @autoreleasepool {
        juce::TemporaryFile movie(".mov");
        writeBlankMovie(movie.getFile());
#ifdef CHORALIM_ENABLE_ONNX
        juce::TemporaryFile temp;
        const fs::path root(temp.getFile().getFullPathName().toStdString());
        writePoseModels(root / "models/hands");
        ProbeRoot scope(root);
#endif
        inspect(movie.getFile());
    }
}
} // namespace choralim::tests

TEST_CASE("Rotated and mirrored camera tracks keep the local review clock", "[video][media-edge]")
{
    const std::atomic<bool> cancel{false};
    for (const auto transform : {CGAffineTransformIdentity,
                                 CGAffineTransformMake(-1, 0, 0, 1, 160, 0),
                                 CGAffineTransformMake(0, -1, 1, 0, 0, 160)}) {
        @autoreleasepool {
            juce::TemporaryFile movie(".mov");
            writeBlankMovie(movie.getFile(), 5, transform);
            const auto result = ca::analyzeHands(movie.getFile(), {}, cancel, 6, true, {{.05, 5, .92}}, {0.});
            CHECK(result.review == "Online review is disabled in this build.");
            REQUIRE(result.hints.size() == 1);
            CHECK(result.hints.front().timeSec == .05);
        }
    }
}
