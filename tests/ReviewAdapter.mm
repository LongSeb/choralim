// SPDX-License-Identifier: GPL-3.0-or-later
// Compile only the review client against inert controls. No AppKit instances,
// event loop, process-wide AppKit swizzling or window server are needed.
#import <AppKit/AppKit.h>
#include <cassert>
#include <thread>

static NSString* enteredText;
static NSModalResponse response;
static unsigned dialogs;

@interface ReviewField : NSObject
@property(copy) NSString* placeholderString;
@property(copy) NSString* stringValue;
- (instancetype)initWithFrame:(NSRect)frame;
@end
@implementation ReviewField
- (instancetype)initWithFrame:(NSRect)frame
{
    assert(frame.size.width > 0 && frame.size.height > 0);
    return [super init];
}
@end

static ReviewField* lastField;

@interface ReviewAlert : NSObject
@property(copy) NSString* messageText;
@property(copy) NSString* informativeText;
@property(strong) ReviewField* accessoryView;
@property(weak) ReviewField* initialFirstResponder;
@property(readonly) ReviewAlert* window;
- (void)addButtonWithTitle:(NSString*)title;
- (NSModalResponse)runModal;
@end
@implementation ReviewAlert {
    unsigned buttons;
}
- (ReviewAlert*)window { return self; }
- (void)addButtonWithTitle:(NSString*)title
{
    assert([title isEqual:(buttons == 0 ? @"Use for session" : @"Cancel")]);
    ++buttons;
}
- (NSModalResponse)runModal
{
    assert(NSThread.isMainThread && buttons == 2);
    assert([self.messageText containsString:@"session"]);
    assert([self.informativeText containsString:@"sends nothing"]);
    assert(self.accessoryView && self.initialFirstResponder == self.accessoryView);
    assert(self.accessoryView.placeholderString.length && !self.accessoryView.stringValue.length);
    ++dialogs;
    lastField = self.accessoryView;
    lastField.stringValue = enteredText;
    return response;
}
@end

#define NSAlert ReviewAlert
#define NSSecureTextField ReviewField
#include "../app/src/OpenAIHandReview.mm"
#undef NSSecureTextField
#undef NSAlert

namespace choralim::tests {

void checkReviewPrompt()
{
    using namespace app;
    assert(!openAIAvailable());
    std::thread worker([] { @autoreleasepool { assert(!promptForReviewKey()); } });
    worker.join();
    assert(dialogs == 0);

    enteredText = @"ignored-on-cancel";
    response = NSAlertSecondButtonReturn;
    assert(!promptForReviewKey() && !openAIAvailable() && dialogs == 1);

    response = NSAlertFirstButtonReturn;
    NSString* oversized = [@"" stringByPaddingToLength:1025 withString:@"x" startingAtIndex:0];
    for (NSString* invalid in @[@" \n\t", oversized, @"embedded space", @"embedded\nline", @"non-ascii-é"]) {
        enteredText = invalid;
        const auto before = dialogs;
        try {
            (void)promptForReviewKey();
            assert(false);
        } catch (const std::invalid_argument& error) {
            assert(std::string_view(error.what()) == "Enter a valid API key without spaces.");
        }
        assert(dialogs == before + 1 && [lastField.stringValue isEqual:@""]);
        assert(!openAIAvailable());
    }

    enteredText = [oversized substringToIndex:1024];
    assert(promptForReviewKey() && openAIAvailable());
    assert([lastField.stringValue isEqual:@""]);
    startupKey.clear();

    enteredText = @" \tmock-test-only\r\n";
    const auto before = dialogs;
    assert(promptForReviewKey() && openAIAvailable());
    assert(dialogs == before + 1 && [lastField.stringValue isEqual:@""]);
    assert(std::getenv("OPENAI_API_KEY") == nullptr);
    assert(promptForReviewKey() && dialogs == before + 1);
    lastField = nil;
    enteredText = nil;
}

// Simulate quitting before the separate environment-key startup checks.
void endReviewSession()
{
    app::startupKey.clear();
}

} // namespace choralim::tests
