#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>

#include "config.h"
#include "log.h"
#include "macos_hints.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static pid_t
focused_pid(void)
{
    AXUIElementRef system = AXUIElementCreateSystemWide();
    if (!system)
        return 0;
    CFTypeRef focused = NULL;
    AXError result = AXUIElementCopyAttributeValue(system, kAXFocusedApplicationAttribute, &focused);
    CFRelease(system);
    pid_t pid = 0;
    if (result == kAXErrorSuccess && focused && CFGetTypeID(focused) == AXUIElementGetTypeID())
        AXUIElementGetPid((AXUIElementRef)focused, &pid);
    if (focused)
        CFRelease(focused);
    return pid;
}

bool
macos_mark_context(CurukScope *scope)
{
    if (!scope)
        return false;
    memset(scope, 0, sizeof *scope);
    pid_t pid = focused_pid();
    if (!pid)
        return false;
    NSRunningApplication *app = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
    if (!app)
        return false;
    const char *name = app.localizedName.UTF8String;
    const char *id = app.bundleIdentifier.UTF8String;
    scope->excluded = config_is_excluded_app(&g_cfg, name) || config_is_excluded_app(&g_cfg, id);
    if (scope->excluded)
        return false;
    if (!id || !id[0])
        id = app.executableURL.path.UTF8String;
    if (!id || !id[0])
        return false;
    int n = snprintf(scope->app, sizeof scope->app, "%s", id);
    if (n <= 0 || (size_t)n >= sizeof scope->app)
        return false;
    scope->pid = (unsigned long)pid;

    CGWindowListOption options = kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements;
    CFArrayRef windows = CGWindowListCopyWindowInfo(options, kCGNullWindowID);
    if (!windows)
        return false;
    bool found = false;
    for (CFIndex i = 0; i < CFArrayGetCount(windows); i++) {
        NSDictionary *w = (NSDictionary *)CFArrayGetValueAtIndex(windows, i);
        if ([[w objectForKey:(NSString *)kCGWindowOwnerPID] intValue] != pid ||
            [[w objectForKey:(NSString *)kCGWindowLayer] intValue] != 0)
            continue;
        CGRect b;
        if (!CGRectMakeWithDictionaryRepresentation(
                (CFDictionaryRef)[w objectForKey:(NSString *)kCGWindowBounds], &b))
            continue;
        scope->x = b.origin.x;
        scope->y = b.origin.y;
        scope->w = b.size.width;
        scope->h = b.size.height;
        scope->identity = [[w objectForKey:(NSString *)kCGWindowNumber] unsignedIntValue];
        found = scope->identity != 0 && scope->w >= 2 && scope->h >= 2;
        break;
    }
    CFRelease(windows);
    return found;
}
