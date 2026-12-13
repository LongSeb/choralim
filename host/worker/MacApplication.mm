// SPDX-License-Identifier: GPL-3.0-or-later
#import <AppKit/AppKit.h>

namespace choralim { namespace host {
void initialiseMacApplication();

void initialiseMacApplication()
{
    @autoreleasepool {
        [NSApplication sharedApplication];
    }
}
} } // namespace choralim::host
