// SPDX-License-Identifier: GPL-3.0-or-later
#include "StudioCamera.h"
#import <AVFoundation/AVFoundation.h>
#import <CoreImage/CoreImage.h>
#import <ImageIO/ImageIO.h>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

// A small capture graph with no physical inputs. Connections, requested
// settings and delegate calls can be inspected without prompting for access.
namespace {
enum class Fault { none, authorization, noDevice, input, audioOnly, output, connection, movie, clock, record };
struct CaptureGraph {
    Fault fault = Fault::none;
    AVAuthorizationStatus permission = AVAuthorizationStatusAuthorized;
    void (^permissionReply)(BOOL) = nil;
    NSString* preset = AVCaptureSessionPreset1280x720;
    NSDictionary* settings = nil;
    CGFloat previewWidth = 0;
    int cameras = 0, videoConnections = 0, audioConnections = 0, starts = 0, stops = 0;
    bool running = false;
    dispatch_queue_t wrapperQueue = nullptr;
    __weak id receiver = nil;
    NSMutableArray* timers = [NSMutableArray array];
};
CaptureGraph graph;

dispatch_queue_t cameraQueue(const char* label, dispatch_queue_attr_t attr)
{
    return graph.wrapperQueue ? graph.wrapperQueue : dispatch_queue_create(label, attr);
}

void schedule(dispatch_time_t, dispatch_queue_t, dispatch_block_t block)
{
    [graph.timers addObject:[block copy]];
}
}

// Without an injected queue, preserve the actual bundle metadata. The
// command-line test executable must still reject a missing usage description.
@interface TestUsage : NSObject
@end
@implementation TestUsage
+ (id)mainBundle { return graph.wrapperQueue ? (id)[self new] : (id)NSBundle.mainBundle; }
- (id)objectForInfoDictionaryKey:(NSString*)key
{
    return [key isEqualToString:@"NSCameraUsageDescription"] ? @"Camera test" : nil;
}
@end

@interface TestVideoDevice : NSObject
@end
@implementation TestVideoDevice
+ (AVAuthorizationStatus)authorizationStatusForMediaType:(AVMediaType)type
{
    if (graph.fault == Fault::authorization) [NSException raise:@"Permission" format:@"Unavailable"];
    return graph.permission;
}
+ (void)requestAccessForMediaType:(AVMediaType)type completionHandler:(void (^)(BOOL))reply
{
    graph.permissionReply = [reply copy];
}
+ (instancetype)defaultDeviceWithMediaType:(AVMediaType)type
{
    ++graph.cameras;
    return graph.fault == Fault::noDevice ? nil : [self new];
}
@end

@interface TestPort : NSObject
@property(copy) AVMediaType mediaType;
@end
@implementation TestPort
@end

@interface TestInput : NSObject
@property(copy) NSArray* ports;
@end
@implementation TestInput
+ (instancetype)deviceInputWithDevice:(TestVideoDevice*)device error:(NSError**)error
{
    auto* input = [self new];
    auto* audio = [TestPort new];
    audio.mediaType = AVMediaTypeAudio;
    auto* video = [TestPort new];
    video.mediaType = AVMediaTypeVideo;
    input.ports = graph.fault == Fault::audioOnly ? @[audio] : @[audio, video];
    return input;
}
@end

@interface TestOutput : NSObject
@end
@implementation TestOutput
@end

@interface TestConnection : NSObject
@end
@implementation TestConnection
- (instancetype)initWithInputPorts:(NSArray*)ports output:(TestOutput*)output
{
    if ((self = [super init])) {
        for (TestPort* port in ports) {
            if ([port.mediaType isEqualToString:AVMediaTypeVideo]) ++graph.videoConnections;
            else ++graph.audioConnections;
        }
    }
    return self;
}
@end

@interface TestFrames : TestOutput
@property(copy) NSDictionary* videoSettings;
@property BOOL alwaysDiscardsLateVideoFrames;
@end
@implementation TestFrames
- (void)setSampleBufferDelegate:(id)delegate queue:(dispatch_queue_t)queue { graph.receiver = delegate; }
@end

@interface TestMovie : TestOutput
@property(weak) id delegate;
@property CMTime maxRecordedDuration;
@property int64_t maxRecordedFileSize;
@end
@implementation TestMovie
- (TestConnection*)connectionWithMediaType:(AVMediaType)type
{
    return graph.fault == Fault::movie ? nil : [TestConnection new];
}
- (void)setOutputSettings:(NSDictionary*)settings forConnection:(TestConnection*)connection
{
    graph.settings = settings;
}
- (void)startRecordingToOutputFileURL:(NSURL*)url recordingDelegate:(id)delegate
{
    if (graph.fault == Fault::record) [NSException raise:@"Recording" format:@"Fixture start failure"];
    ++graph.starts;
}
- (void)stopRecording { ++graph.stops; }
@end

@interface TestSession : NSObject
@property(copy) NSString* sessionPreset;
@end
@implementation TestSession
- (BOOL)canAddInput:(TestInput*)input { return graph.fault != Fault::input; }
- (void)addInputWithNoConnections:(TestInput*)input {}
- (BOOL)canSetSessionPreset:(NSString*)preset { return [graph.preset isEqualToString:preset]; }
- (BOOL)canAddOutput:(TestOutput*)output { return graph.fault != Fault::output; }
- (void)addOutputWithNoConnections:(TestOutput*)output {}
- (BOOL)canAddConnection:(TestConnection*)connection { return graph.fault != Fault::connection; }
- (void)addConnection:(TestConnection*)connection {}
- (void)startRunning { graph.running = true; }
- (void)stopRunning { graph.running = false; }
- (BOOL)running { return graph.running; }
- (CMClockRef)synchronizationClock
{
    return graph.fault == Fault::clock ? nullptr : CMClockGetHostTimeClock();
}
@end

@interface TestPreview : NSObject
@end
@implementation TestPreview
+ (instancetype)contextWithOptions:(NSDictionary*)options { return [self new]; }
- (NSData*)JPEGRepresentationOfImage:(CIImage*)image colorSpace:(CGColorSpaceRef)space options:(NSDictionary*)options
{
    graph.previewWidth = image.extent.size.width;
    return [@"preview" dataUsingEncoding:NSUTF8StringEncoding];
}
@end

// Use test counterparts only inside this translation unit. The original
// protocols reference AVFoundation's concrete types in their signatures.
@protocol TestFramesDelegate @end
@protocol TestOutputDelegate @end
@protocol TestRecordingDelegate @end
#define AVCaptureVideoDataOutputSampleBufferDelegate TestFramesDelegate
#define AVCaptureFileOutputDelegate TestOutputDelegate
#define AVCaptureFileOutputRecordingDelegate TestRecordingDelegate
#define AVCaptureDevice TestVideoDevice
#define AVCaptureInputPort TestPort
#define AVCaptureDeviceInput TestInput
#define AVCaptureSession TestSession
#define AVCaptureOutput TestOutput
#define AVCaptureVideoDataOutput TestFrames
#define AVCaptureFileOutput TestMovie
#define AVCaptureMovieFileOutput TestMovie
#define AVCaptureConnection TestConnection
#define CIContext TestPreview
#define NSBundle TestUsage
#define dispatch_queue_create cameraQueue
#define dispatch_after schedule
#include "../app/src/StudioCamera.mm"
#undef dispatch_after
#undef dispatch_queue_create
#undef NSBundle
#undef CIContext
#undef AVCaptureConnection
#undef AVCaptureMovieFileOutput
#undef AVCaptureFileOutput
#undef AVCaptureVideoDataOutput
#undef AVCaptureOutput
#undef AVCaptureSession
#undef AVCaptureDeviceInput
#undef AVCaptureInputPort
#undef AVCaptureDevice
#undef AVCaptureFileOutputRecordingDelegate
#undef AVCaptureFileOutputDelegate
#undef AVCaptureVideoDataOutputSampleBufferDelegate

namespace {
struct Session {
    dispatch_queue_t queue = dispatch_queue_create("test.camera", DISPATCH_QUEUE_SERIAL);
    ChoralimCameraSession* camera = [[ChoralimCameraSession alloc] initWithQueue:queue];
    juce::TemporaryFile file{".mov"};
    NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:file.getFile().getFullPathName().toRawUTF8()]];
    const CMTime requested = CMTimeMake(10, 1);

    Session() { graph = CaptureGraph{}; }
    ~Session() { drain(); [camera shutdown]; graph = CaptureGraph{}; }
    void drain() { dispatch_sync(queue, ^{}); }
    void begin()
    {
        camera.writing = YES;
        [camera record:url requestedAt:requested];
    }
    void frame(TestOutput* output, int milliseconds)
    {
        CVPixelBufferRef pixels = nullptr;
        REQUIRE(CVPixelBufferCreate(nullptr, 1280, 720, kCVPixelFormatType_32BGRA, nullptr, &pixels) == kCVReturnSuccess);
        CMVideoFormatDescriptionRef description = nullptr;
        REQUIRE(CMVideoFormatDescriptionCreateForImageBuffer(nullptr, pixels, &description) == noErr);
        CMSampleTimingInfo timing{kCMTimeInvalid, CMTimeMake(milliseconds, 1000), kCMTimeInvalid};
        CMSampleBufferRef sample = nullptr;
        REQUIRE(CMSampleBufferCreateReadyWithImageBuffer(nullptr, pixels, description, &timing, &sample) == noErr);
        ChoralimCameraSession* recipient = graph.receiver;
        REQUIRE(recipient != nil);
        [recipient captureOutput:output didOutputSampleBuffer:sample fromConnection:nil];
        CFRelease(sample);
        CFRelease(description);
        CFRelease(pixels);
    }
    void fireTimer(NSUInteger index)
    {
        REQUIRE(graph.timers.count > index);
        dispatch_block_t block = graph.timers[index];
        dispatch_sync(queue, block);
    }
};

TEST_CASE_METHOD(Session, "Camera permission replies cannot revive a disabled session", "[session]")
{
    graph.permission = AVAuthorizationStatusNotDetermined;
    [camera authorize];
    REQUIRE(graph.permissionReply != nil);
    SECTION("late grant") {
        camera.enabled = NO;
        graph.permission = AVAuthorizationStatusAuthorized;
        graph.permissionReply(YES);
    }
    SECTION("refusal") { graph.permissionReply(NO); }
    drain();
    CHECK_FALSE(camera.enabled);
    CHECK(graph.cameras == 0);
}

TEST_CASE_METHOD(Session, "A failed camera graph leaves no running capture or preview", "[session]")
{
    for (const auto fault : {Fault::authorization, Fault::noDevice, Fault::input, Fault::audioOnly, Fault::output,
                              Fault::connection, Fault::movie, Fault::clock}) {
        graph.fault = fault;
        auto* failed = [[ChoralimCameraSession alloc] initWithQueue:queue];
        [failed authorize];
        CHECK_FALSE(failed.enabled);
        CHECK(failed.failure.length > 0);
        CHECK(failed.jpeg == nil);
        CHECK_FALSE(graph.running);
    }
    graph.fault = Fault::none;
    graph.permission = AVAuthorizationStatusDenied;
    [camera authorize];
    REQUIRE(camera.failure.length > 0);
    NSString* original = camera.failure;
    begin();
    CHECK_FALSE(camera.writing);
    CHECK([camera.failure isEqualToString:original]);
}

TEST_CASE_METHOD(Session, "Camera uses video ports exclusively and bounds the silent preview", "[session]")
{
    SECTION("HD") {}
    SECTION("SD fallback") { graph.preset = AVCaptureSessionPreset640x480; }
    [camera authorize];
    REQUIRE(graph.running);
    CHECK(graph.videoConnections == 2);
    CHECK(graph.audioConnections == 0);
    CHECK([graph.settings[AVVideoWidthKey] intValue] == ([graph.preset isEqualToString:AVCaptureSessionPreset1280x720] ? 1280 : 640));
    frame([TestFrames new], 10000);
    CHECK(graph.previewWidth == Catch::Approx(960));
    CHECK(camera.jpeg.length > 0);
    fireTimer(0);
    CHECK(graph.timers.count == 2); // a fresh preview renews the watchdog
    [camera interrupted:[NSNotification notificationWithName:@"test" object:nil]];
    drain();
    CHECK_FALSE(camera.enabled);
    CHECK_FALSE(graph.running);
    CHECK(camera.jpeg == nil);
    fireTimer(1);
    CHECK(graph.timers.count == 2); // no renewal after interruption
}

TEST_CASE_METHOD(Session, "Camera ignores buffered frames and keeps a single recording offset", "[session]")
{
    [camera authorize];
    begin();
    auto* output = [TestMovie new];
    CHECK([camera captureOutputShouldProvideSampleAccurateRecordingStart:output]);
    frame(output, 9990);
    CHECK(graph.starts == 0);
    frame(output, 10042);
    frame(output, 10098);
    CHECK(graph.starts == 1);
    CHECK(camera.offset == Catch::Approx(.042));
    fireTimer(1);
    CHECK(camera.writing);
    [camera stop];
    [camera stop];
    CHECK(graph.stops == 1);
    CHECK(camera.writing);
    REQUIRE(file.getFile().replaceWithData("x", 1));
    NSError* error = nil;
    SECTION("successful file") {}
    SECTION("duration limit with finalized metadata") {
        error = [NSError errorWithDomain:AVFoundationErrorDomain code:AVErrorMaximumDurationReached
                                userInfo:@{AVErrorRecordingSuccessfullyFinishedKey: @YES}];
    }
    [camera captureOutput:output didFinishRecordingToOutputFileAtURL:url fromConnections:@[] error:error];
    drain();
    CHECK_FALSE(camera.writing);
    CHECK(camera.failure == nil);
}

TEST_CASE_METHOD(Session, "Camera abandons a pending movie on timeout or early stop", "[session]")
{
    [camera authorize];
    begin();
    SECTION("first frame timeout") { fireTimer(1); }
    SECTION("preview timeout") { fireTimer(0); }
    SECTION("stop before first frame") { [camera stop]; }
    SECTION("start exception") { graph.fault = Fault::record; frame([TestMovie new], 10001); }
    REQUIRE_FALSE(camera.writing);
    CHECK(camera.failure.length > 0);
    CHECK(graph.starts == 0);
    CHECK_FALSE(file.getFile().exists());
}
TEST_CASE_METHOD(Session, "A failed or empty camera completion cannot be treated as a saved movie", "[session]")
{
    [camera authorize];
    begin();
    auto* output = [TestMovie new];
    frame(output, 10020);
    [camera shutdown];
    REQUIRE(camera.writing);
    NSError* error = nil;
    SECTION("empty metadata") { REQUIRE(file.getFile().create().wasOk()); }
    SECTION("failed limit") {
        error = [NSError errorWithDomain:AVFoundationErrorDomain code:AVErrorMaximumFileSizeReached
                                userInfo:@{AVErrorRecordingSuccessfullyFinishedKey: @NO}];
    }
    [camera captureOutput:output didFinishRecordingToOutputFileAtURL:url fromConnections:@[] error:error];
    drain();
    CHECK_FALSE(camera.writing);
    CHECK(camera.failure.length > 0);
}

TEST_CASE_METHOD(Session, "A public camera requires a preview and a fresh movie path", "[session]")
{
    graph.wrapperQueue = queue;
    choralim::app::StudioCamera wrapper;
    REQUIRE(wrapper.enable());
    drain();
    CHECK_FALSE(wrapper.ready());
    CHECK_THROWS_AS(wrapper.start(file.getFile()), std::runtime_error);
    REQUIRE(wrapper.enable());
    CHECK(graph.cameras == 1);
    frame([TestFrames new], 10000);
    REQUIRE(wrapper.ready());
    CHECK(wrapper.preview().isNotEmpty());
    REQUIRE_THROWS_AS(wrapper.start(file.getFile().withFileExtension("mp4")), std::invalid_argument);
    REQUIRE(file.getFile().create().wasOk());
    REQUIRE_THROWS_AS(wrapper.start(file.getFile()), std::invalid_argument);
    REQUIRE(file.getFile().deleteFile());
    wrapper.start(file.getFile());
    drain();
    REQUIRE(wrapper.writing());
    CHECK(wrapper.offsetSeconds() == 0.);
    CHECK_THROWS_AS(wrapper.start(file.getFile()), std::runtime_error);
    wrapper.stop();
    drain();
    CHECK_FALSE(wrapper.writing());
    CHECK(wrapper.error().isNotEmpty());
    wrapper.disable();
    drain();
    CHECK_FALSE(graph.running);
    CHECK_FALSE(wrapper.ready());
    CHECK_FALSE(file.getFile().exists());
}
} // namespace

#include "StudioMedia.h"
#include "TakeTransport.h"
#include <thread>

TEST_CASE_METHOD(Session, "Stopping a camera take before the first movie frame preserves the DI", "[session]")
{
    graph.wrapperQueue = queue;
    choralim::app::TakeTransport transport(1.);
    choralim::app::TakeSession take(transport);
    choralim::app::StudioMedia media(take);
    choralim::core::CalibrationSnapshot tuning;
    tuning.profile = choralim::core::makeDefaultGuitarProfile(choralim::core::Tuning{});
    juce::var reply;
    media.command(juce::JSON::parse(R"({"action":"enable"})"), tuning, 48000,
                  [&](juce::var value) { reply = value; });
    drain();
    REQUIRE(static_cast<bool>(reply["ok"]));
    frame([TestFrames new], 10000);
    const auto result = media.takeCommand(juce::JSON::parse(R"({"action":"record","camera":true})"), tuning, 48000, true);
    drain();
    REQUIRE(result["phase"].toString() == "recording");
    REQUIRE(take.video() != nullptr);
    const std::vector<float> silence(4800);
    transport.processCapture(silence.data(), silence.size(), 48000);
    media.takeCommand(juce::JSON::parse(R"({"action":"stop"})"), tuning, 48000, true);
    drain();
    media.tick();
    drain();
    for (int i = 0; !take.ready() && i < 1000; ++i) {
        take.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(take.ready());
    CHECK(transport.copySamples() == silence);
    CHECK_FALSE(graph.running);
}
