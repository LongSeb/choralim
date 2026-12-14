// SPDX-License-Identifier: GPL-3.0-or-later
#import <AppKit/AppKit.h>

namespace choralim { namespace host {
void initialiseMacApplication();
void setMacMonitorActivity(bool active);

// Message thread only. Keep the helper responsive while audio is flowing,
// without preventing idle system sleep when the musician walks away.
void setMacMonitorActivity(bool active)
{
    static id token = nil;
    if (active == (token != nil))
        return;
    @autoreleasepool {
        NSProcessInfo* process = [NSProcessInfo processInfo];
        if (active) {
            token = [process beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep
                                              reason:@"Choralim live guitar effects"];
#if !__has_feature(objc_arc)
            [token retain];
#endif
        } else {
            [process endActivity:token];
#if !__has_feature(objc_arc)
            [token release];
#endif
            token = nil;
        }
    }
}

void initialiseMacApplication()
{
    @autoreleasepool {
        [NSApplication sharedApplication];
    }
}
} } // namespace choralim::host
