#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>

#include "config.h"
#include "log.h"
#include "macos_hints.h"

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
    if (!g_cfg.excluded_count)
        return true;
    pid_t pid = focused_pid();
    NSRunningApplication *app = nil;
    if (pid)
        app = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
    else if ([NSWorkspace instancesRespondToSelector:@selector(frontmostApplication)]) /* 10.7+ */
        /* Apps without accessibility support, such as Alacritty, report no focus. */
        app = [[NSWorkspace sharedWorkspace] performSelector:@selector(frontmostApplication)];
    scope->excluded = config_is_excluded_app(&g_cfg, app.localizedName.UTF8String) ||
        config_is_excluded_app(&g_cfg, app.bundleIdentifier.UTF8String);
    return true;
}
