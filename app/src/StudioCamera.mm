// SPDX-License-Identifier: GPL-3.0-or-later
#include "StudioCamera.h"

#import <AVFoundation/AVFoundation.h>
#import <CoreImage/CoreImage.h>
#import <ImageIO/ImageIO.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace {
constexpr int64_t maxMovieBytes = 240LL * 1024 * 1024;
constexpr int maxMovieSeconds = 300;

double hostSeconds()
{
    return CMTimeGetSeconds(CMClockGetTime(CMClockGetHostTimeClock()));
}
} // namespace

// Each enable gets its own delegate. Permission replies, queued frames and notifications
// from a disabled session can never start or change a later session.
@interface ChoralimCameraSession : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate,
                                             AVCaptureFileOutputDelegate,
                                             AVCaptureFileOutputRecordingDelegate>
@property(atomic) BOOL enabled;
@property(atomic) BOOL writing;
@property(atomic) double offset;
@property(atomic, copy) NSString* failure;
@property(atomic, copy) NSString* jpeg;
- (instancetype)initWithQueue:(dispatch_queue_t)queue;
- (void)authorize;
- (void)shutdown;
- (void)record:(NSURL*)url requestedAt:(CMTime)time;
- (void)stop;
@end

@implementation ChoralimCameraSession {
    // Session management, preview and completion handling share a serial background
    // queue. Only the movie sample delegate needs to run on AVFoundation's thread.
    dispatch_queue_t _queue;
    AVCaptureSession* _session;
    AVCaptureVideoDataOutput* _frames;
    AVCaptureMovieFileOutput* _movie;
    CIContext* _context;
    double _lastPreview;
    NSURL* _pending;
    CMTime _requested;
    bool _stopRequested;
}

- (instancetype)initWithQueue:(dispatch_queue_t)queue
{
    if ((self = [super init])) {
        _queue = queue;
        _enabled = YES;
    }
    return self;
}

- (void)fail:(NSString*)message
{
    if (self.enabled) {
        self.failure = message;
        self.enabled = NO;
        [self shutdown];
    }
}

- (void)authorize
{
    if (!self.enabled)
        return;

    @try {
        switch ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo]) {
            case AVAuthorizationStatusNotDetermined: {
                [AVCaptureDevice requestAccessForMediaType:AVMediaTypeVideo completionHandler:^(BOOL granted) {
                    dispatch_async(self->_queue, ^{
                        if (granted)
                            [self authorize];
                        else
                            [self fail:@"Allow camera access in System Settings > Privacy & Security > Camera."];
                    });
                }];
                return;
            }
            case AVAuthorizationStatusAuthorized:
                [self configure];
                return;
            case AVAuthorizationStatusRestricted:
            case AVAuthorizationStatusDenied:
                [self fail:@"Camera access is unavailable. Check System Settings > Privacy & Security > Camera."];
                return;
        }
        [self fail:@"Camera permission is unavailable."];
    } @catch (NSException* exception) {
        [self fail:exception.reason ? exception.reason : @"Unable to start the camera."];
    }
}

- (void)configure
{
    AVCaptureDevice* device = [AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeVideo];
    if (!device) {
        [self fail:@"No camera is connected."];
        return;
    }
    NSError* error = nil;
    AVCaptureDeviceInput* input = [AVCaptureDeviceInput deviceInputWithDevice:device error:&error];
    _session = [AVCaptureSession new];
    if (!input || ![_session canAddInput:input]) {
        [self fail:error ? error.localizedDescription : @"Cannot open this camera."];
        return;
    }
    // Restrict even a multi-port device to video. Never connect an audio port.
    [_session addInputWithNoConnections:input];
    AVCaptureInputPort* video = nil;
    for (AVCaptureInputPort* port in input.ports)
        if ([port.mediaType isEqualToString:AVMediaTypeVideo]) {
            video = port;
            break;
        }
    if (!video) {
        [self fail:@"This camera has no video input."];
        return;
    }

    for (NSString* preset in @[ AVCaptureSessionPreset1280x720, AVCaptureSessionPreset640x480,
                                AVCaptureSessionPresetMedium ])
        if ([_session canSetSessionPreset:preset]) {
            _session.sessionPreset = preset;
            break;
        }

    _frames = [AVCaptureVideoDataOutput new];
    _frames.videoSettings = nil; // Request uncompressed image buffers for Core Image.
    _frames.alwaysDiscardsLateVideoFrames = YES;
    _movie = [AVCaptureMovieFileOutput new];
    _movie.maxRecordedDuration = CMTimeMake(maxMovieSeconds, 1);
    // Allow space for final QuickTime metadata even at the size limit.
    _movie.maxRecordedFileSize = maxMovieBytes - 2 * 1024 * 1024;
    for (AVCaptureOutput* output in @[ _frames, _movie ]) {
        if (![_session canAddOutput:output]) {
            [self fail:@"This camera cannot preview and record together."];
            return;
        }
        [_session addOutputWithNoConnections:output];
        auto* connection = [[AVCaptureConnection alloc] initWithInputPorts:@[ video ] output:output];
        if (![_session canAddConnection:connection]) {
            [self fail:@"Cannot connect the camera to the video output."];
            return;
        }
        [_session addConnection:connection];
    }

    auto* movieConnection = [_movie connectionWithMediaType:AVMediaTypeVideo];
    if (!movieConnection) {
        [self fail:@"Cannot open the video recording connection."];
        return;
    }
    // At 4 Mbps a five-minute take normally fits with room for bitrate peaks.
    const bool hd = [_session.sessionPreset isEqualToString:AVCaptureSessionPreset1280x720];
    if (hd || [_session.sessionPreset isEqualToString:AVCaptureSessionPreset640x480]) {
        [_movie setOutputSettings:@{ AVVideoCodecKey: AVVideoCodecTypeH264,
                                     AVVideoWidthKey: @(hd ? 1280 : 640),
                                     AVVideoHeightKey: @(hd ? 720 : 480),
                                     AVVideoCompressionPropertiesKey: @{ AVVideoAverageBitRateKey: @4000000 } }
                    forConnection:movieConnection];
    }
    _movie.delegate = self;
    _context = [CIContext contextWithOptions:nil];
    [_frames setSampleBufferDelegate:self queue:_queue];

    NSNotificationCenter* center = NSNotificationCenter.defaultCenter;
    for (NSString* name in @[ AVCaptureSessionRuntimeErrorNotification, AVCaptureSessionWasInterruptedNotification ])
        [center addObserver:self selector:@selector(interrupted:) name:name object:_session];
    [center addObserver:self selector:@selector(interrupted:)
                   name:AVCaptureDeviceWasDisconnectedNotification object:device];

    if (!self.enabled)
        return; // disable() already queued shutdown.
    [_session startRunning];
    if (!_session.running || !_session.synchronizationClock) {
        [self fail:@"The camera could not start. Check whether another app is using it."];
        return;
    }
    [self checkFrames];
}

- (void)interrupted:(NSNotification*)notification
{
    NSError* error = notification.userInfo[AVCaptureSessionErrorKey];
    dispatch_async(_queue, ^{
        [self fail:error ? error.localizedDescription : @"Camera interrupted. Enable it again to reconnect."];
    });
}

- (void)checkFrames
{
    // Some drivers stop delivering frames without disconnecting.
    __weak ChoralimCameraSession* weakSession = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC), _queue, ^{
        ChoralimCameraSession* camera = weakSession;
        if (!camera.enabled)
            return;
        if (!camera.jpeg || hostSeconds() - camera->_lastPreview > 5.0)
            [camera fail:@"The camera stopped sending video. Enable it again to reconnect."];
        else
            [camera checkFrames];
    });
}

- (void)shutdown
{
    [NSNotificationCenter.defaultCenter removeObserver:self];
    [self stop];
    [_frames setSampleBufferDelegate:nil queue:nullptr];
    [_session stopRunning];
    _movie.delegate = nil;
    _session = nil;
    _frames = nil;
    if (!self.writing)
        _movie = nil;
    _context = nil;
    self.jpeg = nil;
}

- (void)record:(NSURL*)url requestedAt:(CMTime)time
{
    CMClockRef clock = _session.synchronizationClock;
    if (!self.enabled || !clock) {
        if (!self.failure)
            self.failure = @"Camera stopped before recording.";
        self.writing = NO;
        return;
    }
    _stopRequested = false;
    @synchronized (self) {
        _requested = CMSyncConvertTime(time, CMClockGetHostTimeClock(), clock);
        _pending = url;
    }
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC), _queue, ^{
        @synchronized (self) {
            if (self->_pending != url)
                return;
            self->_pending = nil;
        }
        self->_stopRequested = true;
        [self fail:@"No video frame arrived to start the recording."];
        self->_movie = nil;
        self.writing = NO;
    });
}

- (void)stop
{
    if (!self.writing || _stopRequested)
        return;
    _stopRequested = true;
    @synchronized (self) {
        if (_pending) {
            _pending = nil;
            if (!self.failure)
                self.failure = @"Recording stopped before the first video frame.";
            self.writing = NO;
            return;
        }
    }
    [_movie stopRecording];
    // didFinishRecording is the only point at which a started file can be consumed.
}

- (BOOL)captureOutputShouldProvideSampleAccurateRecordingStart:(AVCaptureOutput*)output
{
    return YES;
}

- (void)beginOnFrame:(CMSampleBufferRef)sample output:(AVCaptureFileOutput*)output
{
    // On macOS starting inside this callback guarantees that this exact frame opens
    // the movie. Ignore buffered frames captured before the user's record command.
    @synchronized (self) {
        if (!_pending || !self.enabled)
            return;
        const double delay = CMTimeGetSeconds(CMTimeSubtract(CMSampleBufferGetPresentationTimeStamp(sample),
                                                             _requested));
        if (!std::isfinite(delay) || delay < 0)
            return;
        NSURL* url = _pending;
        _pending = nil;
        self.offset = delay;
        @try {
            [output startRecordingToOutputFileURL:url recordingDelegate:self];
        } @catch (NSException* exception) {
            self.failure = exception.reason ? exception.reason : @"Cannot start video recording.";
            self.writing = NO;
        }
    }
}

- (void)captureOutput:(AVCaptureOutput*)output didOutputSampleBuffer:(CMSampleBufferRef)sample
       fromConnection:(AVCaptureConnection*)connection
{
    if ([output isKindOfClass:AVCaptureFileOutput.class]) {
        [self beginOnFrame:sample output:(AVCaptureFileOutput*)output];
        return;
    }

    @autoreleasepool {
        const double now = hostSeconds();
        if (!self.enabled || now - _lastPreview < 0.1)
            return;
        CVImageBufferRef buffer = CMSampleBufferGetImageBuffer(sample);
        if (!buffer)
            return;
        CIImage* image = [CIImage imageWithCVPixelBuffer:buffer];
        const CGSize size = image.extent.size;
        // Keep thin fret wires visible during alignment. Use the smaller
        // preview again once the take is rolling.
        const CGFloat side = self.writing ? 384.0 : 960.0;
        const CGFloat scale = std::min<CGFloat>(1, side / std::max(size.width, size.height));
        image = [image imageByApplyingTransform:CGAffineTransformMakeScale(scale, scale)];
        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        NSData* jpeg = [_context JPEGRepresentationOfImage:image colorSpace:space
                     options:@{ (__bridge NSString*)kCGImageDestinationLossyCompressionQuality: @0.6 }];
        CGColorSpaceRelease(space);
        if (jpeg.length > 0) {
            self.jpeg = [jpeg base64EncodedStringWithOptions:0];
            _lastPreview = now;
        }
    }
}

- (void)captureOutput:(AVCaptureFileOutput*)output didFinishRecordingToOutputFileAtURL:(NSURL*)url
      fromConnections:(NSArray<AVCaptureConnection*>*)connections error:(NSError*)error
{
    dispatch_async(_queue, ^{
        const BOOL limit = [error.domain isEqualToString:AVFoundationErrorDomain]
            && (error.code == AVErrorMaximumDurationReached || error.code == AVErrorMaximumFileSizeReached);
        NSNumber* size = nil;
        [url getResourceValue:&size forKey:NSURLFileSizeKey error:nil];
        if (error && !(limit && [error.userInfo[AVErrorRecordingSuccessfullyFinishedKey] boolValue]))
            self.failure = error.localizedDescription;
        else if (size.longLongValue <= 0 || size.longLongValue > maxMovieBytes)
            self.failure = @"The recorded movie is empty or exceeds 240 MiB.";
        if (!self->_session)
            self->_movie = nil;
        self.writing = NO;
    });
}
@end

namespace choralim::app {

struct StudioCamera::Impl {
    dispatch_queue_t queue = dispatch_queue_create("com.choralim.studio.camera", DISPATCH_QUEUE_SERIAL);
    ChoralimCameraSession* camera = nil;
};

StudioCamera::StudioCamera() : impl_(std::make_unique<Impl>()) {}
StudioCamera::~StudioCamera() { disable(); }

bool StudioCamera::enable()
{
    if (impl_->camera.enabled)
        return true;
    if (writing())
        throw std::runtime_error("Wait for the camera to finish saving the movie.");
    NSString* usage = [NSBundle.mainBundle objectForInfoDictionaryKey:@"NSCameraUsageDescription"];
    if (usage.length == 0)
        throw std::runtime_error("This build has no camera permission description.");
    auto* camera = [[ChoralimCameraSession alloc] initWithQueue:impl_->queue];
    impl_->camera = camera;
    dispatch_async(impl_->queue, ^{ [camera authorize]; });
    return true;
}

bool StudioCamera::ready() const { return impl_->camera.enabled && impl_->camera.jpeg != nil; }
bool StudioCamera::writing() const { return impl_->camera.writing; }
double StudioCamera::offsetSeconds() const { return impl_->camera.offset; }

juce::String StudioCamera::error() const
{
    return juce::String::fromUTF8(impl_->camera.failure.UTF8String);
}

juce::String StudioCamera::preview() const
{
    return ready() ? juce::String::fromUTF8(impl_->camera.jpeg.UTF8String) : juce::String{};
}

void StudioCamera::disable()
{
    auto* camera = impl_->camera;
    if (camera.enabled) {
        camera.enabled = NO;
        dispatch_async(impl_->queue, ^{ [camera shutdown]; });
    }
}

void StudioCamera::start(const juce::File& output)
{
    const CMTime requested = CMClockGetTime(CMClockGetHostTimeClock());
    if (!ready())
        throw std::runtime_error("The camera is not ready.");
    if (writing())
        throw std::runtime_error("A movie is already being recorded or saved.");
    if (!output.hasFileExtension(".mov") || output.exists() || !output.getParentDirectory().isDirectory())
        throw std::invalid_argument("Choose a new .mov file in an existing folder.");

    NSString* path = [NSString stringWithUTF8String:output.getFullPathName().toRawUTF8()];
    if (!path)
        throw std::invalid_argument("Invalid camera output path.");
    NSURL* url = [NSURL fileURLWithPath:path];
    auto* camera = impl_->camera;
    camera.failure = nil;
    camera.offset = 0;
    camera.writing = YES;
    dispatch_async(impl_->queue, ^{ [camera record:url requestedAt:requested]; });
}

void StudioCamera::stop()
{
    auto* camera = impl_->camera;
    if (camera.writing)
        dispatch_async(impl_->queue, ^{ [camera stop]; });
}

} // namespace choralim::app
