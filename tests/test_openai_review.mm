// SPDX-License-Identifier: GPL-3.0-or-later
// CTest media.openai-review. No real network, media or credentials.
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include "OpenAIHandReview.h"
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <stdexcept>
#include <thread>

using namespace choralim::app;
using namespace std::chrono_literals;

namespace choralim::tests {
void checkReviewPrompt();
void endReviewSession();
}

static std::atomic<int> calls{}, stopped{};
static std::atomic<bool> cancel{};
static NSString* mode;
static NSString* expectedModel;
static NSInteger status;
static NSUInteger expectedFrames;

static NSData* json(id obj)
{
    return [NSJSONSerialization dataWithJSONObject:obj options:0 error:nil];
}

static NSData* mockResponse(NSUInteger first, NSUInteger count)
{
    auto* rows = [NSMutableArray array];
    for (NSUInteger n = first; n < first + count; ++n) {
        NSMutableDictionary* index = [@{@"fret": @(n % 24 + 1), @"confidence": @0.9, @"stringNumber": @2,
                         @"stringConfidence": @0.75} mutableCopy];
        auto* pinky = @{@"fret": @9, @"confidence": @0.6, @"stringNumber": @0, @"stringConfidence": @0};
        NSMutableDictionary* row = [@{@"frameIndex": @(n), @"index": index, @"middle": NSNull.null,
                       @"ring": NSNull.null, @"pinky": pinky} mutableCopy];
        if ([mode isEqual:@"occluded"] || ([mode isEqual:@"partial"] && n % 2)) {
            row[@"index"] = NSNull.null;
            row[@"pinky"] = NSNull.null;
        }
        if ([mode isEqual:@"all"]) {
            row[@"middle"] = @{@"fret": @2, @"confidence": @0.7, @"stringNumber": @7, @"stringConfidence": @1};
            row[@"ring"] = @{@"fret": @4, @"confidence": @0.8, @"stringNumber": @1, @"stringConfidence": @0.3};
        }
        if ([mode isEqual:@"wrong"]) row[@"frameIndex"] = @(first + count);
        if ([mode isEqual:@"duplicate"]) row[@"frameIndex"] = @(first);
        if ([mode isEqual:@"missing"]) [row removeObjectForKey:@"ring"];
        if ([mode isEqual:@"extra"]) row[@"thumb"] = NSNull.null;
        if ([mode isEqual:@"boolIndex"]) row[@"frameIndex"] = @NO;
        if ([mode isEqual:@"fraction"]) row[@"frameIndex"] = @0.25;
        if ([mode isEqual:@"badFret"]) index[@"fret"] = @25;
        if ([mode isEqual:@"open"]) index[@"fret"] = @0;
        if ([mode isEqual:@"fractionalFret"]) index[@"fret"] = @1.9;
        if ([mode isEqual:@"badString"]) index[@"stringNumber"] = @8;
        if ([mode isEqual:@"zeroString"]) index[@"stringNumber"] = @0;
        if ([mode isEqual:@"zeroEvidence"]) index[@"stringConfidence"] = @0;
        if ([mode isEqual:@"badConfidence"]) index[@"confidence"] = @1.01;
        if ([mode isEqual:@"bool"]) index[@"confidence"] = @YES;
        if ([mode isEqual:@"negative"]) index[@"stringConfidence"] = @(-0.1);
        if ([mode isEqual:@"numericString"]) index[@"fret"] = @"1";
        if ([mode isEqual:@"nullConfidence"]) index[@"confidence"] = NSNull.null;
        if ([mode isEqual:@"extraContact"]) index[@"extra"] = @0;
        if ([mode isEqual:@"badType"]) row[@"ring"] = @42;
        if ([mode isEqual:@"truncated"] && first == 8) break;
        [rows insertObject:row atIndex:0]; // deliberately return reverse order
    }
    NSString* text = [[NSString alloc] initWithData:json(@{@"frames":rows}) encoding:NSUTF8StringEncoding];
    if ([mode isEqual:@"badJson"]) text = @"[INVALID SECRET-FIXTURE";
    if ([mode isEqual:@"badRoot"]) text = @"[]";
    auto* part = @{@"type":@"output_text", @"text":text};
    NSMutableDictionary* message = [@{@"type":@"message", @"role":@"assistant", @"status":@"completed",
                       @"content":@[part]} mutableCopy];
    if ([mode isEqual:@"refusal"]) message[@"content"] = @[@{@"type":@"refusal",@"refusal":@"SECRET-FIXTURE"}];
    if ([mode isEqual:@"split"]) message[@"content"] = @[part,part];
    if ([mode isEqual:@"incompleteMessage"]) message[@"status"] = @"incomplete";
    if ([mode isEqual:@"wrongRole"]) message[@"role"] = @"user";
    NSMutableDictionary* envelope = [@{@"status":@"completed", @"output":@[@{@"type":@"reasoning"},message]} mutableCopy];
    if ([mode isEqual:@"incomplete"]) envelope[@"status"] = @"incomplete";
    if ([mode isEqual:@"errorObject"]) envelope[@"error"] = @{@"message":@"SECRET-FIXTURE"};
    if ([mode isEqual:@"incompleteDetails"]) envelope[@"incomplete_details"] = @{@"reason":@"max_output_tokens"};
    if ([mode isEqual:@"duplicateMessage"]) envelope[@"output"] = @[message,message];
    if ([mode isEqual:@"noMessage"]) envelope[@"output"] = @[];
    if ([mode isEqual:@"malformed"]) return [@"SECRET-FIXTURE" dataUsingEncoding:NSUTF8StringEncoding];
    if ([mode isEqual:@"oversized"]) return [NSMutableData dataWithLength:1024*1024+1];
    return json(envelope);
}

@interface MockTransport : NSURLProtocol
@end
@implementation MockTransport
+ (BOOL)canInitWithRequest:(NSURLRequest*)req { return YES; }
+ (NSURLRequest*)canonicalRequestForRequest:(NSURLRequest*)req { return req; }
- (void)stopLoading { ++stopped; }
- (void)startLoading
{
    auto* req = self.request;
    const auto first = static_cast<NSUInteger>(calls++) * 8;
    assert([req.URL.absoluteString isEqual:@"https://api.openai.com/v1/responses"]);
    assert([req.HTTPMethod isEqual:@"POST"]);
    assert([[req valueForHTTPHeaderField:@"Authorization"] isEqual:@"Bearer mock-test-only"]);
    assert([[req valueForHTTPHeaderField:@"Content-Type"] isEqual:@"application/json"]);
    auto* data = req.HTTPBody;
    if (!data) {
        auto* stream = req.HTTPBodyStream;
        auto* buf = [NSMutableData data];
        [stream open];
        uint8_t bytes[2048];
        NSInteger n;
        while ((n = [stream read:bytes maxLength:sizeof bytes]) > 0)
            [buf appendBytes:bytes length:static_cast<NSUInteger>(n)];
        [stream close];
        data = buf;
    }
    NSDictionary* body = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
    assert([body[@"model"] isEqual:expectedModel]);
    assert([body[@"store"] isEqual:@NO]);
    assert([body[@"instructions"] containsString:@"occluded"]);
    NSDictionary* fmt = body[@"text"][@"format"];
    assert([fmt[@"type"] isEqual:@"json_schema"] && [fmt[@"strict"] isEqual:@YES]);
    NSDictionary* schema = fmt[@"schema"];
    assert([schema[@"additionalProperties"] isEqual:@NO]);
    NSDictionary* frameSpec = schema[@"properties"][@"frames"];
    NSDictionary* range = frameSpec[@"items"][@"properties"][@"frameIndex"];
    const auto count = MIN(expectedFrames-first,8UL);
    assert([range[@"minimum"] unsignedIntegerValue] == first);
    assert([range[@"maximum"] unsignedIntegerValue] == first + count - 1);
    assert([frameSpec[@"minItems"] unsignedIntegerValue] == count);
    assert([frameSpec[@"maxItems"] unsignedIntegerValue] == count);
    NSArray* content = body[@"input"][0][@"content"];
    assert(content.count == 1 + 2 * count);
    assert([content[0][@"text"] isEqual:@"Calibration: nut → 12"]);
    for (NSUInteger n=0;n<count;++n) {
        assert(([content[1+2*n][@"text"] isEqual:[NSString stringWithFormat:@"frameIndex %@",@(n+first)]]));
        assert([content[2+2*n][@"type"] isEqual:@"input_image"]);
        assert([content[2+2*n][@"detail"] isEqual:@"high"]);
        assert([content[2+2*n][@"image_url"] isEqual:@"data:image/jpeg;base64,/9j/2Q=="]);
    }
    if ([mode isEqual:@"hang"] && first == 8) return;
    if ([mode isEqual:@"timeout"]) {
        auto* err = [NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorTimedOut
                                     userInfo:@{NSLocalizedDescriptionKey:@"SECRET-FIXTURE"}];
        [self.client URLProtocol:self didFailWithError:err];
        return;
    }
    auto* http = [[NSHTTPURLResponse alloc] initWithURL:req.URL statusCode:status HTTPVersion:@"HTTP/1.1"
                                          headerFields:@{@"Content-Type":@"application/json"}];
    if ([mode isEqual:@"redirect"]) {
        auto* other = [NSURLRequest requestWithURL:[NSURL URLWithString:@"https://invalid.invalid/"]];
        [self.client URLProtocol:self wasRedirectedToRequest:other redirectResponse:http];
        return;
    }
    [self.client URLProtocol:self didReceiveResponse:http cacheStoragePolicy:NSURLCacheStorageNotAllowed];
    [self.client URLProtocol:self didLoadData:mockResponse(first,count)];
    [self.client URLProtocolDidFinishLoading:self];
}
@end

@interface NSURLSessionConfiguration (Mock)
+ (instancetype)mockConfiguration;
@end
@implementation NSURLSessionConfiguration (Mock)
+ (instancetype)mockConfiguration
{
    auto* cfg = [self mockConfiguration]; // swapped at test startup
    cfg.protocolClasses = @[MockTransport.class];
    return cfg;
}
@end

static auto run(NSString* scenario, NSUInteger n = 1, NSInteger code = 200)
{
    calls = 0;
    mode = scenario;
    status = code;
    expectedFrames = n;
    std::vector<ReviewFrame> frames;
    for (NSUInteger i=0;i<n;++i)
        frames.push_back({i + 0.25,"/9j/2Q=="}); // only SOI and EOI needed by the transport
    if ([scenario isEqual:@"time"]) frames.back().timeSec = NAN;
    if ([scenario isEqual:@"invalid"]) frames.back().jpegBase64 = "***";
    if ([scenario isEqual:@"invalidUtf8"]) frames.back().jpegBase64 = "\xff";
    if ([scenario isEqual:@"png"]) frames.back().jpegBase64 = "YWJjZA==";
    if ([scenario isEqual:@"big"]) frames.back().jpegBase64.resize(4*1024*1024+1);
    return reviewHands(frames,"nut → 12",cancel);
}

static void fails(NSString* scenario, NSUInteger n = 1, NSInteger code = 200)
{
    try {
        (void)run(scenario,n,code);
        assert(false);
    } catch (const std::runtime_error& e) {
        std::string s(e.what());
        assert(s.find("mock-test-only")==std::string::npos && s.find("SECRET-FIXTURE")==std::string::npos && s.find("/9j/2Q==")==std::string::npos);
        if ([scenario isEqual:@"timeout"]) assert(s.find("timed out")!=std::string::npos);
    }
}

int main()
{
    @autoreleasepool {
        unsetenv("OPENAI_API_KEY");
        unsetenv("CHORALIM_OPENAI_MODEL");
        method_exchangeImplementations(class_getClassMethod(NSURLSessionConfiguration.class,@selector(ephemeralSessionConfiguration)),
                                       class_getClassMethod(NSURLSessionConfiguration.class,@selector(mockConfiguration)));
        assert(!openAIAvailable());
        assert(openAIModel()=="gpt-6.3-astra");
        fails(@"noKey");
        assert(calls == 0);
        choralim::tests::checkReviewPrompt();
        assert(calls == 0); // Adding a key alone never authorizes a review.
        expectedModel = @"gpt-6.3-astra";
        assert(run(@"ok").size() == 1 && calls == 1); // MockTransport verifies the trimmed key.
        choralim::tests::endReviewSession();
        assert(!openAIAvailable());
        setenv("OPENAI_API_KEY","bad\r\nkey",1);
        assert(!openAIAvailable());
        setenv("OPENAI_API_KEY","mock-test-only",1);
        initializeOpenAIReview();
        assert(std::getenv("OPENAI_API_KEY") == nullptr);
        assert(openAIAvailable());
        assert(run(@"empty",0).empty() && calls == 0);
        for (NSString* name in @[@"time",@"invalid",@"invalidUtf8",@"png",@"big"]) {
            fails(name,9);
            assert(calls == 0);
        }
        fails(@"limit",33);
        assert(calls == 0);
        cancel = true;
        assert(run(@"cancel").empty() && calls == 0);
        cancel = false;
        auto hints = run(@"ok",32);
        assert(calls == 4 && hints.size() == 32);
        for (unsigned i=0;i<32;++i) {
            auto& h = hints[i];
            assert(h.timeSec==i+0.25 && h.confidence==0.9);
            assert(std::abs(h.fret - (0.9*(i%24+1)+0.6*9)/1.5) < 1e-9);
            assert(h.contacts[0].fret==i%24+1 && h.contacts[0].stringNumber==2 && h.contacts[0].stringConfidence==0.75);
            assert(h.contacts[1].confidence==0 && h.contacts[2].confidence==0);
            assert(h.contacts[3].fret==9 && h.contacts[3].stringNumber==0);
        }
        setenv("CHORALIM_OPENAI_MODEL","mock-vision-1",1);
        assert(openAIModel()=="mock-vision-1");
        expectedModel = @"mock-vision-1";
        hints = run(@"all");
        assert(hints[0].contacts[1].stringNumber == 7 && hints[0].contacts[2].fret == 4);
        assert(run(@"occluded",2).empty());
        hints = run(@"partial",11);
        assert(hints.size()==6 && hints.back().timeSec==10.25 && calls==2);
        fails(@"truncated",9);
        assert(calls==2);
        for (NSString* s in @[@"wrong",@"duplicate",@"missing",@"extra",@"boolIndex",@"fraction",
              @"badFret",@"open",@"fractionalFret",@"badString",@"zeroString",@"zeroEvidence",
              @"badConfidence",@"bool",@"negative",@"numericString",@"nullConfidence",@"extraContact",
              @"badType",@"badJson",@"badRoot",@"refusal",@"split",@"incompleteMessage",@"wrongRole",
              @"incomplete",@"errorObject",@"incompleteDetails",@"duplicateMessage",@"noMessage",@"malformed",@"oversized",@"timeout"])
            fails(s,2);
        for (int code : {301,400,401,429,503})
            fails(@"http",1,code);
        const auto redirectStart = std::chrono::steady_clock::now();
        fails(@"redirect",1,307);
        assert(std::chrono::steady_clock::now() - redirectStart < 1s);
        assert(calls==1);
        const int before = stopped;
        const auto start = std::chrono::steady_clock::now();
        calls = 0;
        std::thread trigger([] {
            while (calls < 2) std::this_thread::sleep_for(1ms);
            std::this_thread::sleep_for(15ms);
            cancel = true;
        });
        assert(run(@"hang",17).empty());
        trigger.join();
        for (int i=0; i<100 && stopped==before; ++i) std::this_thread::sleep_for(5ms);
        assert(stopped > before && calls==2 && std::chrono::steady_clock::now()-start < 1s);
        puts("PASS: simulated session prompt, mocked Responses requests, validation, privacy, redirects, cancellation and timeout");
    }
}
