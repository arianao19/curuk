/*
 * platform/macos/macos.m - macOS platform implementation
 */
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <CoreText/CoreText.h>

#include "curuk.h"
#include "ipc.h"
#include "log.h"
#include "macos_hints.h"
#include "macos_hotkey.h"
#include "macos_shell.h"
#include "panel.h"
#include "platform_draw.h"
#include "shell.h"

#include <stdlib.h>
#include <string.h>

static void macos_mouse_move(double x, double y);
static void macos_mouse_position(Point *p);
static void macos_mouse_click(MouseBtn btn, double x, double y);
static void macos_mouse_dclick(double x, double y);
static void macos_mouse_scroll(double dx, double dy);
static bool macos_mouse_drag(double x0, double y0, double x1, double y1);
static void macos_panel_acquire(void);
static void macos_panel_draw(Rect screen);
static void macos_panel_animate(bool on);
static bool macos_panel_frontmost(void);
static bool macos_panel_scope(CurukScope *scope);
static void macos_run(void);
static void macos_quit(void);
static void macos_screen_bounds(Point at, Rect *r);
static int macos_screens(Rect *out, int max);
static void macos_cleanup(void);
static void macos_overlay_show(Rect screen);
static void macos_overlay_hide(void);
static bool macos_rebind(const char *keys);
static bool setup_event_tap(void);
static void rest_event_tap(void);

static const struct platform_ops macos_ops = {
    .mouse_move              = macos_mouse_move,
    .mouse_position          = macos_mouse_position,
    .mouse_click             = macos_mouse_click,
    .mouse_dclick            = macos_mouse_dclick,
    .mouse_scroll            = macos_mouse_scroll,
    .mouse_drag              = macos_mouse_drag,
    .panel_acquire           = macos_panel_acquire,
    .panel_release           = rest_event_tap,
    .panel_show              = macos_overlay_show,
    .key_label               = macos_key_label,
    .panel_hide              = macos_overlay_hide,
    .panel_draw              = macos_panel_draw,
    .panel_animate           = macos_panel_animate,
    .panel_frontmost         = macos_panel_frontmost,
    .panel_scope             = macos_panel_scope,
    .run                     = macos_run,
    .quit                    = macos_quit,
    .screen_bounds           = macos_screen_bounds,
    .screens                 = macos_screens,
    .rebind                  = macos_rebind,
    .notify                  = macos_shell_notify,
    .tray_show               = macos_shell_tray_show,
};

static CGContextRef g_draw_ctx = NULL;
static NSRect g_overlay_frame = {{0, 0}, {0, 0}};
static Rect g_panel_screen = {0, 0, 0, 0};

static double
screen_top(NSRect frame)
{
    NSScreen *primary = [[NSScreen screens] objectAtIndex:0];
    return NSMaxY(primary.frame) - NSMaxY(frame);
}

static void
argb_to_rgba(uint32_t argb, double *r, double *g, double *b, double *a)
{
    *a = ((argb >> 24) & 0xFF) / 255.0;
    *r = ((argb >> 16) & 0xFF) / 255.0;
    *g = ((argb >>  8) & 0xFF) / 255.0;
    *b = ((argb >>  0) & 0xFF) / 255.0;
}

static void
macos_draw_fill_rect(Rect r, uint32_t argb)
{
    if (!g_draw_ctx) return;
    double rv, gv, bv, av;
    argb_to_rgba(argb, &rv, &gv, &bv, &av);
    CGContextSetRGBFillColor(g_draw_ctx, rv, gv, bv, av);
    CGContextFillRect(g_draw_ctx, CGRectMake(r.x, r.y, r.w, r.h));
}

static void
macos_draw_rect(Rect r, uint32_t argb, double line_width)
{
    if (!g_draw_ctx) return;
    double rv, gv, bv, av;
    argb_to_rgba(argb, &rv, &gv, &bv, &av);
    CGContextSetRGBStrokeColor(g_draw_ctx, rv, gv, bv, av);
    CGContextSetLineWidth(g_draw_ctx, line_width);
    CGContextStrokeRect(g_draw_ctx, CGRectMake(r.x, r.y, r.w, r.h));
}

static void
macos_draw_text(double x, double y, const char *text,
                uint32_t argb, double font_size)
{
    if (!g_draw_ctx) return;
    double rv, gv, bv, av;
    argb_to_rgba(argb, &rv, &gv, &bv, &av);

    CGContextSaveGState(g_draw_ctx);
    CGContextTranslateCTM(g_draw_ctx, x, y);
    CGContextScaleCTM(g_draw_ctx, 1.0, -1.0);

    CFStringRef cftext = CFStringCreateWithCString(NULL, text, kCFStringEncodingUTF8);
    CTFontRef font = CTFontCreateWithName(CFSTR("Menlo"), font_size, NULL);
    const CGFloat components[] = { rv, gv, bv, av };
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGColorRef color = CGColorCreate(space, components);
    CGColorSpaceRelease(space);
    CFStringRef keys[] = { kCTFontAttributeName, kCTForegroundColorAttributeName };
    CFTypeRef vals[] = { font, color };
    CFDictionaryRef attrs = CFDictionaryCreate(NULL, (const void **)keys,
        (const void **)vals, 2, &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks);
    CFAttributedStringRef astr = CFAttributedStringCreate(NULL, cftext, attrs);
    CTLineRef line = CTLineCreateWithAttributedString(astr);

    CGContextSetTextPosition(g_draw_ctx, 0, 0);
    CTLineDraw(line, g_draw_ctx);

    CFRelease(line);
    CFRelease(astr);
    CFRelease(attrs);
    CGColorRelease(color);
    CFRelease(font);
    CFRelease(cftext);
    CGContextRestoreGState(g_draw_ctx);
}

@interface CurukOverlayView : NSView
@end

@implementation CurukOverlayView
- (BOOL)isOpaque { return NO; }
- (BOOL)acceptsFirstResponder { return NO; }
- (void)drawRect:(NSRect)dirtyRect
{
    (void)dirtyRect;
#if __MAC_OS_X_VERSION_MIN_REQUIRED >= 101000
    CGContextRef ctx = [[NSGraphicsContext currentContext] CGContext];
#else
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    CGContextRef ctx = [[NSGraphicsContext currentContext] graphicsPort];
#pragma clang diagnostic pop
#endif
    NSRect bounds = self.bounds;
    CGContextTranslateCTM(ctx, 0, bounds.size.height);
    CGContextScaleCTM(ctx, 1.0, -1.0);
    CGContextTranslateCTM(ctx, -g_overlay_frame.origin.x, -screen_top(g_overlay_frame));
    CGContextClearRect(ctx, CGRectMake(0, 0, bounds.size.width, bounds.size.height));
    g_draw_ctx = ctx;
    panel_draw(g_panel_screen);
    g_draw_ctx = NULL;
}
@end

static NSWindow *g_overlay_win = nil;
static CurukOverlayView *g_overlay_view = nil;
static CFMachPortRef g_event_tap = NULL;
static CFFileDescriptorRef g_ipc_fdref = NULL;
static CFRunLoopSourceRef g_ipc_src = NULL;
static bool g_frontmost = false;

static void
overlay_create(void)
{
    NSRect frame = g_overlay_frame;
    g_overlay_win = [[NSWindow alloc]
        initWithContentRect:frame
                  styleMask:NSWindowStyleMaskBorderless
                    backing:NSBackingStoreBuffered
                      defer:NO];
    [g_overlay_win setReleasedWhenClosed:NO];
    [g_overlay_win setOpaque:NO];
    /* Blended by the window server: filling it in drawRect costs ~25 ms of CPU
       per open at 5K. */
    [g_overlay_win setBackgroundColor:[NSColor colorWithCalibratedWhite:0 alpha:PANEL_SCRIM_ALPHA / 255.0]];
    [g_overlay_win setLevel:NSScreenSaverWindowLevel];
    [g_overlay_win setIgnoresMouseEvents:YES];
    [g_overlay_win setCollectionBehavior:
        NSWindowCollectionBehaviorCanJoinAllSpaces |
        NSWindowCollectionBehaviorStationary |
        NSWindowCollectionBehaviorIgnoresCycle];
    [g_overlay_win setHasShadow:NO];
    g_overlay_view = [[CurukOverlayView alloc] initWithFrame:frame];
    g_overlay_view.wantsLayer = YES;
    g_overlay_win.contentView = g_overlay_view;
}

/* A hidden window keeps its full-screen IOSurfaces (≈140 MB on Retina), so
   drop it; recreating on open is cheaper than holding that while idle. */
static void
overlay_destroy(void)
{
    [g_overlay_win close];
    [g_overlay_win release];
    g_overlay_win = nil;
    [g_overlay_view release];
    g_overlay_view = nil;
}

static void
macos_overlay_show(Rect screen)
{
    dispatch_async(dispatch_get_main_queue(), ^{
        /* Panel rects are top-left global (CG); Cocoa frames are bottom-left. */
        NSScreen *primary = [[NSScreen screens] objectAtIndex:0];
        g_overlay_frame = NSMakeRect(screen.x, NSMaxY(primary.frame) - screen.y - screen.h,
                                     screen.w, screen.h);
        if (!g_overlay_win)
            overlay_create();
        [g_overlay_win setFrame:g_overlay_frame display:NO]; /* drawn once, below */
        [g_overlay_view setFrame:g_overlay_win.contentView.bounds];
        [g_overlay_win orderFront:nil];
        [g_overlay_win setIgnoresMouseEvents:YES];
        g_frontmost = true;
        [g_overlay_view setNeedsDisplay:YES];
    });
}

static void
macos_overlay_hide(void)
{
    dispatch_async(dispatch_get_main_queue(), ^{
        g_frontmost = false;
        overlay_destroy();
    });
}

static int
macos_screens(Rect *out, int max)
{
    NSArray *screens = [NSScreen screens];
    int n = 0;
    for (NSScreen *screen in screens) {
        if (n == max)
            break;
        NSRect f = screen.frame;
        out[n++] = (Rect){ f.origin.x, screen_top(f), f.size.width, f.size.height };
    }
    return n;
}

static void
macos_screen_bounds(Point at, Rect *r)
{
    Rect all[CURUK_SCREENS_MAX];
    int n = macos_screens(all, CURUK_SCREENS_MAX);
    *r = n > 0 ? nearest_screen(all, n, at) : (Rect){ 0, 0, 0, 0 };
}

static CGMouseButton cg_button(MouseBtn btn)
{
    switch (btn) {
    case MOUSE_RIGHT: return kCGMouseButtonRight;
    case MOUSE_MIDDLE: return kCGMouseButtonCenter;
    default: return kCGMouseButtonLeft;
    }
}

static CGEventType cg_down(MouseBtn btn)
{
    switch (btn) {
    case MOUSE_RIGHT: return kCGEventRightMouseDown;
    case MOUSE_MIDDLE: return kCGEventOtherMouseDown;
    default: return kCGEventLeftMouseDown;
    }
}

static CGEventType cg_up(MouseBtn btn)
{
    switch (btn) {
    case MOUSE_RIGHT: return kCGEventRightMouseUp;
    case MOUSE_MIDDLE: return kCGEventOtherMouseUp;
    default: return kCGEventLeftMouseUp;
    }
}

static void
post_release_event(CGEventRef e)
{
    if (!e)
        return;
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
}

static CGEventRef
create_mouse_event(CGEventType type, CGPoint pt, CGMouseButton btn)
{
    return CGEventCreateMouseEvent(NULL, type, pt, btn);
}

static void
macos_mouse_move(double x, double y)
{
    post_release_event(create_mouse_event(kCGEventMouseMoved, CGPointMake(x, y), kCGMouseButtonLeft));
}

static void
macos_mouse_position(Point *p)
{
    if (!p)
        return;
    CGEventRef e = CGEventCreate(NULL);
    if (!e) {
        p->x = 0;
        p->y = 0;
        return;
    }
    CGPoint pt = CGEventGetLocation(e);
    CFRelease(e);
    p->x = pt.x;
    p->y = pt.y;
}

static void
macos_mouse_click(MouseBtn btn, double x, double y)
{
    CGPoint pt = CGPointMake(x, y);
    CGMouseButton cb = cg_button(btn);
    post_release_event(create_mouse_event(cg_down(btn), pt, cb));
    post_release_event(create_mouse_event(cg_up(btn), pt, cb));
}

static void
macos_mouse_dclick(double x, double y)
{
    CGPoint pt = CGPointMake(x, y);
    CGEventRef e[4];
    e[0] = create_mouse_event(kCGEventLeftMouseDown, pt, kCGMouseButtonLeft);
    e[1] = create_mouse_event(kCGEventLeftMouseUp, pt, kCGMouseButtonLeft);
    e[2] = create_mouse_event(kCGEventLeftMouseDown, pt, kCGMouseButtonLeft);
    e[3] = create_mouse_event(kCGEventLeftMouseUp, pt, kCGMouseButtonLeft);
    if (e[2])
        CGEventSetIntegerValueField(e[2], kCGMouseEventClickState, 2);
    if (e[3])
        CGEventSetIntegerValueField(e[3], kCGMouseEventClickState, 2);
    for (int i = 0; i < 4; i++)
        post_release_event(e[i]);
}

static void
macos_mouse_scroll(double dx, double dy)
{
    CGEventRef e = CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitLine, 2,
        (int32_t)(-dy), (int32_t)(-dx));
    if (e)
        CGEventSetFlags(e, 0); /* a held Shift would turn it sideways */
    post_release_event(e);
}

/* One scoped press, move, release: left button down at the anchor, held while
   moving to the drop point, released at the drop point even after a failure. */
static bool
macos_mouse_drag(double x0, double y0, double x1, double y1)
{
    CGPoint from = CGPointMake(x0, y0), to = CGPointMake(x1, y1);
    CGEventRef down = create_mouse_event(kCGEventLeftMouseDown, from, kCGMouseButtonLeft);
    if (!down)
        return false;
    CGEventPost(kCGHIDEventTap, down);
    CFRelease(down);
    CGEventRef move = create_mouse_event(kCGEventLeftMouseDragged, to, kCGMouseButtonLeft);
    bool ok = true;
    if (move) {
        CGEventPost(kCGHIDEventTap, move);
        CFRelease(move);
    } else {
        ok = false;
    }
    CGEventRef up = create_mouse_event(kCGEventLeftMouseUp, to, kCGMouseButtonLeft);
    if (up) {
        CGEventPost(kCGHIDEventTap, up);
        CFRelease(up);
    } else {
        ok = false;
    }
    return ok;
}

static bool
macos_panel_frontmost(void)
{
    return g_frontmost;
}

static void
macos_panel_acquire(void)
{
    /* Without the tap the overlay could not be typed into or dismissed. */
    if (setup_event_tap())
        return;
    curuk_notify("Curuk needs Accessibility access",
                 "Allow Curuk in System Settings > Privacy & Security > Accessibility.");
    panel_close();
}

static void
macos_panel_draw(Rect screen)
{
    g_panel_screen = screen;
    dispatch_async(dispatch_get_main_queue(), ^{
        if (g_overlay_view)
            [g_overlay_view setNeedsDisplay:YES];
    });
}

/* Runs only while a movement key is held. */
@interface CurukGlide : NSObject
@end
static NSTimer *g_glide = nil;
static NSTimeInterval g_glide_at;
@implementation CurukGlide
- (void)tick:(NSTimer *)timer
{
    (void)timer;
    if (!g_event_tap || !CGEventTapIsEnabled(g_event_tap)) {
        panel_close(); /* the release would never arrive */
        return;
    }
    NSTimeInterval now = [[NSProcessInfo processInfo] systemUptime];
    double dt = now - g_glide_at;
    g_glide_at = now;
    panel_tick(dt);
}
@end

static void
macos_panel_animate(bool on)
{
    [g_glide invalidate];
    g_glide = nil;
    if (!on)
        return;
    CGDirectDisplayID display = CGMainDisplayID();
    uint32_t found = 0;
    CGGetDisplaysWithPoint(CGPointMake(g_panel_screen.x, g_panel_screen.y), 1, &display, &found);
    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(display);
    double hz = mode ? CGDisplayModeGetRefreshRate(mode) : 0; /* 0 on some built-in panels */
    CGDisplayModeRelease(mode);
    CurukGlide *target = [[CurukGlide alloc] init];
    g_glide_at = [[NSProcessInfo processInfo] systemUptime];
    g_glide = [NSTimer scheduledTimerWithTimeInterval:1 / (hz > 0 ? hz : 60) target:target
                                             selector:@selector(tick:) userInfo:nil repeats:YES];
    [target release]; /* the timer keeps it */
}

static bool
macos_panel_scope(CurukScope *scope)
{
    return macos_mark_context(scope);
}

static void on_activate(void *ud) { (void)ud; panel_open(); }

static bool
macos_rebind(const char *keys)
{
    macos_hotkey_unregister_all_impl();
    return !keys[0] || macos_hotkey_register_impl(keys, on_activate, NULL);
}

static void
ipc_fd_callback(CFFileDescriptorRef fdref, CFOptionFlags callbackTypes, void *info)
{
    (void)callbackTypes;
    (void)info;
    ipc_dispatch();
    CFFileDescriptorEnableCallBacks(fdref, kCFFileDescriptorReadCallBack);
}

static void
setup_ipc_runloop(void)
{
    int fd = ipc_server_fd();
    if (fd < 0 || g_ipc_fdref)
        return;
    CFFileDescriptorContext ctx = { 0, NULL, NULL, NULL, NULL };
    g_ipc_fdref = CFFileDescriptorCreate(NULL, fd, false, ipc_fd_callback, &ctx);
    if (!g_ipc_fdref)
        return;
    CFFileDescriptorEnableCallBacks(g_ipc_fdref, kCFFileDescriptorReadCallBack);
    g_ipc_src = CFFileDescriptorCreateRunLoopSource(NULL, g_ipc_fdref, 0);
    if (!g_ipc_src) {
        CFRelease(g_ipc_fdref);
        g_ipc_fdref = NULL;
        return;
    }
    CFRunLoopAddSource(CFRunLoopGetMain(), g_ipc_src, kCFRunLoopDefaultMode);
}

/* Keys whose press went to the grid: their repeats and release stay out of the app. */
static bool g_swallowed[128];

/* Panel key for a press or release, 0 for keys the grid does not use. */
static int
panel_key_for(CGKeyCode code, CGEventRef event)
{
    switch (code) {
    case 36: case 76: return '\r';
    case 53: return 27;
    case 51: case 117: return 127;
    case 126: return KEY_UP;
    case 125: return KEY_DOWN;
    case 123: return KEY_LEFT;
    case 124: return KEY_RIGHT;
    case 116: return KEY_PAGE_UP;
    case 121: return KEY_PAGE_DOWN;
    case 48: return '\t';
    case 49: return ' ';
    }
    /* By position; the character only for keys outside the letter rows. */
    int key = macos_keycode_ascii(code);
    UniChar uc[4] = {0};
    UniCharCount count = 0;
    if (!key) {
        CGEventKeyboardGetUnicodeString(event, 4, &count, uc);
        if (count > 0 && uc[0] < 0x80)
            key = (int)uc[0];
    }
    return key;
}

static CGEventRef
key_tap_callback(CGEventTapProxy proxy, CGEventType type, CGEventRef event, void *refcon)
{
    (void)proxy;
    (void)refcon;
    if (type == kCGEventTapDisabledByTimeout) {
        if (g_event_tap)
            CGEventTapEnable(g_event_tap, true);
        if (g_glide)
            panel_close(); /* a release may have been missed */
        return event;
    }
    if (type == kCGEventFlagsChanged)
        return g_mode == MODE_PANEL ? NULL : event;
    if (type != kCGEventKeyDown && type != kCGEventKeyUp)
        return event;
    CGKeyCode code = (CGKeyCode)CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode);
    bool *swallowed = code < 128 ? &g_swallowed[code] : NULL;
    if (type == kCGEventKeyUp || g_mode != MODE_PANEL) {
        bool ours = swallowed && *swallowed && (type == kCGEventKeyUp ||
            CGEventGetIntegerValueField(event, kCGKeyboardEventAutorepeat));
        if (swallowed && (type == kCGEventKeyUp || !ours))
            *swallowed = false;
        if (ours && type == kCGEventKeyUp)
            panel_key_up(panel_key_for(code, event));
        rest_event_tap();
        return ours ? NULL : event;
    }

    if (macos_hotkey_is_registered(code, CGEventGetFlags(event)))
        return event; /* the hotkey itself closes the grid */
    int key = panel_key_for(code, event);
    if (!key)
        return event;
    if (swallowed)
        *swallowed = true;
    panel_key(key | (CGEventGetFlags(event) & kCGEventFlagMaskShift ? KEY_SHIFT : 0));
    return NULL;
}

static void
drop_event_tap(void)
{
    if (!g_event_tap)
        return;
    CGEventTapEnable(g_event_tap, false);
    CFMachPortInvalidate(g_event_tap);
    CFRelease(g_event_tap);
    g_event_tap = NULL;
}

/* Every keystroke on the system waits for the tap to answer, so it exists only
   while the grid is open or the release of a key it took is still to come.
   Deferred: this also runs inside the tap's own callback. */
static void
rest_event_tap(void)
{
    dispatch_async(dispatch_get_main_queue(), ^{
        if (g_mode != MODE_PANEL && !memchr(g_swallowed, true, sizeof g_swallowed))
            drop_event_tap();
    });
}

/* True when a working tap exists. One that macOS disabled, as when the
   permission is withdrawn, is replaced. */
static bool
setup_event_tap(void)
{
    if (g_event_tap && CGEventTapIsEnabled(g_event_tap))
        return true;
    drop_event_tap();
    CGEventMask mask = CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp) |
        CGEventMaskBit(kCGEventFlagsChanged);
    g_event_tap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap,
        kCGEventTapOptionDefault, mask, key_tap_callback, NULL);
    if (!g_event_tap)
        return false;
    CFRunLoopSourceRef src = CFMachPortCreateRunLoopSource(NULL, g_event_tap, 0);
    if (!src) {
        drop_event_tap();
        return false;
    }
    CFRunLoopAddSource(CFRunLoopGetMain(), src, kCFRunLoopDefaultMode);
    CFRelease(src);
    CGEventTapEnable(g_event_tap, true);
    return true;
}

static void
macos_cleanup(void)
{
    macos_hotkey_unregister_all_impl();
    overlay_destroy();
    drop_event_tap();
    if (g_ipc_src) {
        CFRunLoopRemoveSource(CFRunLoopGetMain(), g_ipc_src, kCFRunLoopDefaultMode);
        CFRelease(g_ipc_src);
        g_ipc_src = NULL;
    }
    if (g_ipc_fdref) {
        CFFileDescriptorInvalidate(g_ipc_fdref);
        CFRelease(g_ipc_fdref);
        g_ipc_fdref = NULL;
    }
}

static void
macos_quit(void)
{
    macos_cleanup();
    [NSApp terminate:nil];
}

static void
macos_run(void)
{
    [NSApp run];
}

int
platform_settings(const char *config_path)
{
    return macos_settings_run(config_path);
}

int
platform_install(bool install, const char *config_path)
{
    (void)config_path;
    /* A bundle is installed by moving it; launchers index /Applications. */
    printf(install ? "Build the app with `make macos-app` and drag build/macos/Curuk.app to /Applications.\n"
                     "Start at login is in Settings.\n"
                   : "Quit Curuk, turn off Start at login in Settings, then move Curuk.app to the Trash.\n");
    return 0;
}

/* Accessibility can be granted while we run: retry the tap until it works. */
@interface CurukTapRetry : NSObject
@end
@implementation CurukTapRetry
- (void)tick:(NSTimer *)timer
{
    if (!setup_event_tap())
        return;
    [timer invalidate];
    rest_event_tap();
    macos_shell_input_ready();
    LOG_INFO("Accessibility granted; grid keys active");
}
@end

void
platform_init(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    g_ops = &macos_ops;
    platform_draw_set(macos_draw_fill_rect, macos_draw_rect, macos_draw_text);

    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];

    bool hotkey_ok = false;
    if (!g_cfg.kb_open[0]) {
        LOG_WARN("keybindings.open is empty — daemon hotkey disabled; use `curuk panel` "
                 "or bind a shortcut to launch it");
    } else if (!macos_hotkey_register_impl(g_cfg.kb_open, on_activate, NULL)) {
        LOG_WARN("failed to register panel hotkey '%s' (taken by the system or VoiceOver, "
                 "or invalid); use `curuk panel` or change [keybindings] open", g_cfg.kb_open);
    } else {
        hotkey_ok = true;
    }
    bool input_ready = setup_event_tap(); /* only to learn if it is allowed */
    rest_event_tap();
    if (!input_ready) {
        LOG_WARN("event tap unavailable (grant Accessibility permission) — grid keys start "
                 "working as soon as it is granted");
        [NSTimer scheduledTimerWithTimeInterval:2.0 target:[[CurukTapRetry alloc] init]
                                       selector:@selector(tick:) userInfo:nil repeats:YES];
    }
    setup_ipc_runloop();
    macos_shell_start(input_ready);
    if (hotkey_ok)
        LOG_INFO("curuk %s ready (macOS) — open hotkey: %s, or `curuk panel`",
                 CURUK_VERSION, g_cfg.kb_open);
    else
        LOG_INFO("curuk %s ready (macOS) — open via `curuk panel` only", CURUK_VERSION);
    macos_run();
    [pool drain];
}
