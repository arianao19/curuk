/*
 * macos_shell.m - menu bar item, notifications, login item, settings window.
 *
 * Manual retain/release and frame layout so one binary runs on 10.6 and
 * current macOS. Newer APIs are found at run time (class by name,
 * respondsToSelector, dlsym), not with @available: its helper in compiler-rt
 * is built for 10.7, and Snow Leopard must keep working.
 */
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#if defined(__has_include)
#if __has_include(<UserNotifications/UserNotifications.h>)
#import <UserNotifications/UserNotifications.h>
#define CURUK_HAVE_UN 1
#endif
#endif

#include "config.h"
#include "curuk.h"
#include "ipc.h"
#include "log.h"
#include "macos_hotkey.h"
#include "macos_shell.h"
#include "panel.h"
#include "shell.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#define SETTINGS_SHOW_NOTE @CURUK_APP_ID ".settings.show"
#define APPKIT_10_9 1265 /* NSAppKitVersionNumber10_9 */

/* Calls below are reached only after a run-time check that the API exists. */
#define RUNTIME_CHECKED_BEGIN _Pragma("clang diagnostic push") \
    _Pragma("clang diagnostic ignored \"-Wunguarded-availability\"") \
    _Pragma("clang diagnostic ignored \"-Wunguarded-availability-new\"") \
    _Pragma("clang diagnostic ignored \"-Wdeprecated-declarations\"")
#define RUNTIME_CHECKED_END _Pragma("clang diagnostic pop")

static NSString *
str(const char *s)
{
    NSString *v = s ? [NSString stringWithUTF8String:s] : nil;
    return v ? v : @"";
}

static bool
is_bundled(void)
{
    NSBundle *b = [NSBundle mainBundle];
    return b.bundleIdentifier.length > 0 && [b.bundlePath hasSuffix:@".app"];
}

/* ── login item ────────────────────────────────────────────────────────────
 * A per-user LaunchAgent works on every version from 10.6 on. A bundled app
 * is started through LaunchServices by bundle id, so moving it keeps working.
 */

static NSString *
login_plist_path(void)
{
    return [NSHomeDirectory() stringByAppendingPathComponent:
        @"Library/LaunchAgents/" CURUK_APP_ID ".plist"];
}

static bool
login_enabled(void)
{
    NSDictionary *d = [NSDictionary dictionaryWithContentsOfFile:login_plist_path()];
    NSArray *args = [d objectForKey:@"ProgramArguments"];
    if (![args isKindOfClass:[NSArray class]] || args.count == 0)
        return false;
    return [[NSFileManager defaultManager] isExecutableFileAtPath:[args objectAtIndex:0]];
}

static bool
login_set(bool on, const char *config_path)
{
    NSString *path = login_plist_path();
    NSFileManager *fm = [NSFileManager defaultManager];
    if (!on)
        return ![fm fileExistsAtPath:path] || [fm removeItemAtPath:path error:NULL];
    NSMutableArray *args = [NSMutableArray array];
    if (is_bundled()) {
        [args addObjectsFromArray:[NSArray arrayWithObjects:@"/usr/bin/open", @"-b", @CURUK_APP_ID, nil]];
        if (config_path && strcmp(config_path, config_default_path() ? config_default_path() : "") != 0)
            [args addObjectsFromArray:[NSArray arrayWithObjects:@"--args", @"-c", str(config_path), nil]];
    } else {
        [args addObject:[[NSBundle mainBundle] executablePath]];
        if (config_path)
            [args addObjectsFromArray:[NSArray arrayWithObjects:@"-c", str(config_path), nil]];
    }
    NSDictionary *plist = [NSDictionary dictionaryWithObjectsAndKeys:
        @CURUK_APP_ID, @"Label",
        args, @"ProgramArguments",
        [NSNumber numberWithBool:YES], @"RunAtLoad",
        @"Interactive", @"ProcessType",
        @"Aqua", @"LimitLoadToSessionType",
        nil];
    [fm createDirectoryAtPath:[path stringByDeletingLastPathComponent]
        withIntermediateDirectories:YES attributes:nil error:NULL];
    return [plist writeToFile:path atomically:YES];
}

/* ── helpers shared by daemon and settings ─────────────────────────────── */

/* Create the config with the current hotkey when missing, then open it. */
static void
open_config_file(const char *config_path)
{
    if (!config_path)
        return;
    if (access(config_path, F_OK) != 0) {
        Config d;
        config_defaults(&d);
        char q[KEY_MAX * 2 + 3];
        if (!config_quote(d.kb_open, q, sizeof q) ||
            !config_set(config_path, "keybindings", "open", q))
            return;
    }
    /* Default text editor on every version; .toml often has no handler. */
    @try {
        [NSTask launchedTaskWithLaunchPath:@"/usr/bin/open"
                                 arguments:[NSArray arrayWithObjects:@"-t", str(config_path), nil]];
    } @catch (NSException *e) {
        LOG_ERR("cannot open %s: %s", config_path, e.reason.UTF8String);
    }
}

static void
spawn_settings(void)
{
    NSMutableArray *args = [NSMutableArray array];
    if (g_config_path)
        [args addObjectsFromArray:[NSArray arrayWithObjects:@"-c", str(g_config_path), nil]];
    [args addObject:@"settings"];
    @try {
        [NSTask launchedTaskWithLaunchPath:[[NSBundle mainBundle] executablePath] arguments:args];
    } @catch (NSException *e) {
        LOG_ERR("cannot start settings: %s", e.reason.UTF8String);
    }
}

/* ── menu bar icon ─────────────────────────────────────────────────────── */

/* 18 pt template glyph: framed 2x2 grid with an aim dot, drawn at 2x. */
static NSImage *
tray_image(void)
{
    const int px = 36;
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef c = CGBitmapContextCreate(NULL, px, px, 8, 0, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(cs);
    if (!c)
        return nil;
    CGContextSetRGBStrokeColor(c, 0, 0, 0, 1);
    CGContextSetRGBFillColor(c, 0, 0, 0, 1);
    CGContextSetLineWidth(c, 3);
    CGRect box = CGRectMake(5.5, 5.5, 25, 25);
    CGFloat r = 5;
    CGContextMoveToPoint(c, CGRectGetMinX(box) + r, CGRectGetMinY(box));
    CGContextAddArcToPoint(c, CGRectGetMaxX(box), CGRectGetMinY(box), CGRectGetMaxX(box), CGRectGetMaxY(box), r);
    CGContextAddArcToPoint(c, CGRectGetMaxX(box), CGRectGetMaxY(box), CGRectGetMinX(box), CGRectGetMaxY(box), r);
    CGContextAddArcToPoint(c, CGRectGetMinX(box), CGRectGetMaxY(box), CGRectGetMinX(box), CGRectGetMinY(box), r);
    CGContextAddArcToPoint(c, CGRectGetMinX(box), CGRectGetMinY(box), CGRectGetMaxX(box), CGRectGetMinY(box), r);
    CGContextClosePath(c);
    CGContextStrokePath(c);
    CGContextSetLineWidth(c, 2);
    CGFloat mid = px / 2.0;
    CGContextMoveToPoint(c, mid, 7); CGContextAddLineToPoint(c, mid, mid - 5);
    CGContextMoveToPoint(c, mid, mid + 5); CGContextAddLineToPoint(c, mid, px - 7);
    CGContextMoveToPoint(c, 7, mid); CGContextAddLineToPoint(c, mid - 5, mid);
    CGContextMoveToPoint(c, mid + 5, mid); CGContextAddLineToPoint(c, px - 7, mid);
    CGContextStrokePath(c);
    CGContextFillEllipseInRect(c, CGRectMake(mid - 2.5, mid - 2.5, 5, 5));
    CGImageRef img = CGBitmapContextCreateImage(c);
    CGContextRelease(c);
    if (!img)
        return nil;
    NSImage *image = [[[NSImage alloc] initWithCGImage:img size:NSMakeSize(18, 18)] autorelease];
    CGImageRelease(img);
    [image setTemplate:YES];
    return image;
}

@interface CurukShell : NSObject <NSApplicationDelegate, NSMenuDelegate>
@end

static CurukShell *g_shell;
static NSStatusItem *g_item;
static NSMenuItem *g_grant_item;
static NSMenuItem *g_open_item;
static bool g_input_ready = true;

@implementation CurukShell
- (void)openGrid:(id)sender
{
    (void)sender;
    /* After the menu closes, so the scope is the app the user was in. */
    [self performSelector:@selector(openGridNow) withObject:nil afterDelay:0];
}
- (void)openGridNow { panel_open(); }
- (void)settings:(id)sender { (void)sender; spawn_settings(); }
- (void)openConfig:(id)sender { (void)sender; open_config_file(g_config_path); }
- (void)quit:(id)sender { (void)sender; if (g_ops) g_ops->quit(); }
- (void)grantAccess:(id)sender
{
    (void)sender;
    NSURL *url = [NSURL URLWithString:
        @"x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility"];
    if (![[NSWorkspace sharedWorkspace] openURL:url])
        [[NSWorkspace sharedWorkspace] openURL:
            [NSURL fileURLWithPath:@"/System/Library/PreferencePanes/Security.prefPane"]];
}
- (void)menuNeedsUpdate:(NSMenu *)menu
{
    (void)menu;
    NSString *title = g_cfg.kb_open[0]
        ? [NSString stringWithFormat:@"Open Grid  (%@)", str(g_cfg.kb_open)]
        : @"Open Grid";
    [g_open_item setTitle:title];
    [g_grant_item setHidden:g_input_ready];
}
/* Double-clicking Curuk.app while it runs opens the settings. */
- (BOOL)applicationShouldHandleReopen:(NSApplication *)app hasVisibleWindows:(BOOL)flag
{
    (void)app;
    (void)flag;
    spawn_settings();
    return NO;
}
@end

static NSMenuItem *
menu_add(NSMenu *m, NSString *title, SEL action)
{
    NSMenuItem *it = [m addItemWithTitle:title action:action keyEquivalent:@""];
    [it setTarget:g_shell];
    return it;
}

void
macos_shell_tray_show(bool show)
{
    if (!show) {
        if (g_item) {
            [[NSStatusBar systemStatusBar] removeStatusItem:g_item];
            [g_item release];
            g_item = nil;
        }
        return;
    }
    if (g_item)
        return;
    NSMenu *menu = [[[NSMenu alloc] initWithTitle:@"Curuk"] autorelease];
    [menu setDelegate:g_shell];
    [menu setAutoenablesItems:NO];
    NSMenuItem *ver = [menu addItemWithTitle:[NSString stringWithFormat:@"Curuk %s", CURUK_VERSION]
                                      action:NULL keyEquivalent:@""];
    [ver setEnabled:NO];
    g_grant_item = menu_add(menu, @"Grant Accessibility Access…", @selector(grantAccess:));
    [menu addItem:[NSMenuItem separatorItem]];
    g_open_item = menu_add(menu, @"Open Grid", @selector(openGrid:));
    menu_add(menu, @"Settings…", @selector(settings:));
    menu_add(menu, @"Open Config File", @selector(openConfig:));
    [menu addItem:[NSMenuItem separatorItem]];
    menu_add(menu, @"Quit Curuk", @selector(quit:));

    g_item = [[[NSStatusBar systemStatusBar] statusItemWithLength:NSSquareStatusItemLength] retain];
    NSImage *img = tray_image();
RUNTIME_CHECKED_BEGIN
    if ([g_item respondsToSelector:@selector(button)]) { /* 10.10+ */
        g_item.button.image = img;
        g_item.button.toolTip = @"Curuk";
    } else {
        [g_item setImage:img];
        [g_item setHighlightMode:YES];
        [g_item setToolTip:@"Curuk"];
    }
RUNTIME_CHECKED_END
    [g_item setMenu:menu];
    [g_shell menuNeedsUpdate:menu];
}

/* ── notifications ─────────────────────────────────────────────────────── */

void
macos_shell_notify(const char *title, const char *body)
{
    NSString *t = str(title), *b = str(body);
    if (is_bundled()) {
        /* Classes by name: no weak class references, which 10.6 cannot bind. */
#ifdef CURUK_HAVE_UN
        Class center = NSClassFromString(@"UNUserNotificationCenter");
        Class content_class = NSClassFromString(@"UNMutableNotificationContent");
        Class request_class = NSClassFromString(@"UNNotificationRequest");
RUNTIME_CHECKED_BEGIN
        if (center && content_class && request_class) { /* 10.14+ */
            UNUserNotificationCenter *c = [center currentNotificationCenter];
            [c requestAuthorizationWithOptions:UNAuthorizationOptionAlert
                             completionHandler:^(BOOL granted, NSError *error) {
                (void)error;
                if (!granted)
                    return;
                UNMutableNotificationContent *content = [[[content_class alloc] init] autorelease];
                content.title = t;
                content.body = b;
                static unsigned long seq;
                NSString *ident = [NSString stringWithFormat:@"curuk-%lu", ++seq];
                [c addNotificationRequest:[request_class requestWithIdentifier:ident
                                                                               content:content
                                                                               trigger:nil]
                    withCompletionHandler:nil];
            }];
            return;
        }
RUNTIME_CHECKED_END
#endif
        Class note_class = NSClassFromString(@"NSUserNotification");
        Class note_center = NSClassFromString(@"NSUserNotificationCenter");
RUNTIME_CHECKED_BEGIN
        if (note_class && note_center) { /* 10.8-10.13 */
            NSUserNotification *n = [[[note_class alloc] init] autorelease];
            n.title = t;
            n.informativeText = b;
            [[note_center defaultUserNotificationCenter] deliverNotification:n];
            return;
        }
RUNTIME_CHECKED_END
    } else if (NSAppKitVersionNumber >= APPKIT_10_9) {
        /* Unbundled binary: notification centre needs a bundle, so ask
           osascript; text goes as argv, never into the script source. */
        @try {
            [NSTask launchedTaskWithLaunchPath:@"/usr/bin/osascript" arguments:[NSArray arrayWithObjects:
                @"-e", @"on run argv", @"-e",
                @"display notification (item 2 of argv) with title (item 1 of argv)",
                @"-e", @"end run", t, b, nil]];
            return;
        } @catch (NSException *e) {
            (void)e;
        }
    }
    /* 10.6/10.7: no notification centre; the menu bar tooltip carries it. */
    if (g_item) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        [g_item setToolTip:[NSString stringWithFormat:@"Curuk — %@: %@", t, b]];
#pragma clang diagnostic pop
    }
}

/* ── daemon start ──────────────────────────────────────────────────────── */

void
macos_shell_input_ready(void)
{
    g_input_ready = true;
    [g_grant_item setHidden:YES];
}

void
macos_shell_start(bool input_ready)
{
    g_shell = [[CurukShell alloc] init];
    [NSApp setDelegate:g_shell];
    g_input_ready = input_ready;
    if (curuk_tray_wanted())
        macos_shell_tray_show(true);
    if (!input_ready) {
        /* System prompt once (10.9+); the menu item stays until granted. */
        Boolean (*trusted)(CFDictionaryRef) =
            (Boolean (*)(CFDictionaryRef))dlsym(RTLD_DEFAULT, "AXIsProcessTrustedWithOptions");
        if (trusted) {
            /* Value of kAXTrustedCheckOptionPrompt, which 10.6 does not export. */
            NSDictionary *opts = [NSDictionary dictionaryWithObject:(id)kCFBooleanTrue
                                                             forKey:@"AXTrustedCheckOptionPrompt"];
            trusted((CFDictionaryRef)opts);
        }
        curuk_notify("Curuk needs Accessibility access",
                     "Allow Curuk in System Settings > Privacy & Security > Accessibility. "
                     "The grid works as soon as it is allowed.");
    }
}

/* ── settings window ───────────────────────────────────────────────────── */

@interface CurukSettings : NSObject <NSWindowDelegate>
{
@public
    const char *path;
    Config cfg;
    bool login_was;
    NSWindow *window;
    NSTextField *hotkey, *step, *status;
    NSStepper *stepper;
    NSTextView *apps;
    NSButton *tray, *notify, *login;
}
@end

static NSTextField *
label(NSView *v, NSString *text, NSRect r, bool small)
{
    NSTextField *l = [[[NSTextField alloc] initWithFrame:r] autorelease];
    [l setStringValue:text];
    [l setBezeled:NO];
    [l setDrawsBackground:NO];
    [l setEditable:NO];
    [l setSelectable:NO];
    if (small) {
        [l setFont:[NSFont systemFontOfSize:[NSFont smallSystemFontSize]]];
        [l setTextColor:[NSColor disabledControlTextColor]];
    } else {
        [l setAlignment:NSTextAlignmentRight];
    }
    [v addSubview:l];
    return l;
}

static NSButton *
checkbox(NSView *v, NSString *title, NSRect r, bool on)
{
    NSButton *b = [[[NSButton alloc] initWithFrame:r] autorelease];
    [b setButtonType:NSButtonTypeSwitch];
    [b setTitle:title];
    [b setState:on ? NSControlStateValueOn : NSControlStateValueOff];
    [v addSubview:b];
    return b;
}

static NSButton *
button(NSView *v, NSString *title, NSRect r, id target, SEL action, NSString *key)
{
    NSButton *b = [[[NSButton alloc] initWithFrame:r] autorelease];
    [b setTitle:title];
    [b setBezelStyle:NSBezelStyleRounded];
    [b setTarget:target];
    [b setAction:action];
    [b setKeyEquivalent:key];
    [v addSubview:b];
    return b;
}

@implementation CurukSettings
- (void)build
{
    const CGFloat W = 480, H = 410, lx = 20, lw = 140, cx = 168;
    window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, W, H)
                                         styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                                           backing:NSBackingStoreBuffered
                                             defer:NO];
    [window setTitle:@"Curuk Settings"];
    [window setDelegate:self];
    [window setReleasedWhenClosed:NO];
    NSView *v = [window contentView];

    label(v, @"Open hotkey:", NSMakeRect(lx, 364, lw, 20), false);
    hotkey = [[[NSTextField alloc] initWithFrame:NSMakeRect(cx, 362, 200, 24)] autorelease];
    [hotkey setStringValue:str(cfg.kb_open)];
    [[hotkey cell] setPlaceholderString:@"off"];
    [v addSubview:hotkey];
    label(v, @"e.g. alt+; or cmd+shift+g; empty = off",
          NSMakeRect(cx, 340, W - cx - 16, 16), true);

    label(v, @"Scroll step:", NSMakeRect(lx, 306, lw, 20), false);
    step = [[[NSTextField alloc] initWithFrame:NSMakeRect(cx, 304, 50, 24)] autorelease];
    [step setIntegerValue:cfg.scroll_step];
    [v addSubview:step];
    stepper = [[[NSStepper alloc] initWithFrame:NSMakeRect(cx + 54, 302, 19, 27)] autorelease];
    [stepper setMinValue:1];
    [stepper setMaxValue:64];
    [stepper setIncrement:1];
    [stepper setValueWraps:NO];
    [stepper setIntegerValue:cfg.scroll_step];
    [stepper setTarget:self];
    [stepper setAction:@selector(stepped:)];
    [v addSubview:stepper];
    label(v, @"Lines per Shift+h/j/k/l (1-64).", NSMakeRect(cx + 80, 308, 220, 16), true);

    label(v, @"Excluded apps:", NSMakeRect(lx, 270, lw, 20), false);
    NSScrollView *sv = [[[NSScrollView alloc] initWithFrame:NSMakeRect(cx, 196, 290, 94)] autorelease];
    [sv setBorderType:NSBezelBorder];
    [sv setHasVerticalScroller:YES];
    NSSize cs = [sv contentSize];
    apps = [[[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, cs.width, cs.height)] autorelease];
    [apps setRichText:NO];
    [apps setFont:[NSFont systemFontOfSize:[NSFont systemFontSize]]];
    [apps setAutomaticQuoteSubstitutionEnabled:NO];
    [apps setAutoresizingMask:NSViewWidthSizable];
    char list[CURUK_EXCLUDED_MAX * CURUK_APP_MAX];
    settings_apps_text(&cfg, list, sizeof list);
    [apps setString:str(list)];
    [sv setDocumentView:apps];
    [v addSubview:sv];
    label(v, @"App name or bundle id, one per line.",
          NSMakeRect(cx, 176, W - cx - 16, 16), true);

    tray = checkbox(v, @"Show icon in the menu bar", NSMakeRect(cx, 140, 290, 20), cfg.tray);
    notify = checkbox(v, @"Show notifications", NSMakeRect(cx, 114, 290, 20), cfg.notify);
    login_was = login_enabled();
    login = checkbox(v, @"Start Curuk at login", NSMakeRect(cx, 88, 290, 20), login_was);

    status = label(v, @"", NSMakeRect(lx, 54, W - 2 * lx, 18), true);
    [status setAlignment:NSTextAlignmentLeft];

    button(v, @"Open Config File", NSMakeRect(lx - 6, 12, 150, 32), self, @selector(openFile:), @"");
    button(v, @"Cancel", NSMakeRect(W - 210, 12, 96, 32), self, @selector(cancel:), @"\033");
    button(v, @"Save", NSMakeRect(W - 110, 12, 96, 32), self, @selector(save:), @"\r");

    [hotkey setNextKeyView:step];
    [step setNextKeyView:apps];
    [apps setNextKeyView:tray];
    [tray setNextKeyView:notify];
    [notify setNextKeyView:login];
    [login setNextKeyView:hotkey];
    [window setInitialFirstResponder:hotkey];
    [window center];
}
- (void)stepped:(id)sender { (void)sender; [step setIntegerValue:[stepper integerValue]]; }
- (void)fail:(NSString *)msg
{
    [status setTextColor:[NSColor redColor]];
    [status setStringValue:msg];
    NSBeep();
}
- (void)openFile:(id)sender { (void)sender; open_config_file(path); }
- (void)cancel:(id)sender { (void)sender; [window close]; }
- (void)save:(id)sender
{
    (void)sender;
    [window makeFirstResponder:nil]; /* commit the field being edited */
    SettingsForm form = {
        .hotkey = [hotkey stringValue].UTF8String,
        .scroll_step = [step stringValue].UTF8String,
        .apps = [apps string].UTF8String,
        .tray = [tray state] == NSControlStateValueOn,
        .notify = [notify state] == NSControlStateValueOn,
    };
    SettingsResult r = settings_save(path, &cfg, &form, macos_hotkey_valid);
    NSView *focus[] = { [SETTINGS_BAD_HOTKEY] = hotkey, [SETTINGS_BAD_STEP] = step,
                        [SETTINGS_BAD_APPS] = apps };
    if (r >= SETTINGS_BAD_HOTKEY) {
        [self fail:str(settings_message(r))];
        if (r != SETTINGS_WRITE_FAILED)
            [window makeFirstResponder:focus[r]];
        return;
    }
    bool l = [login state] == NSControlStateValueOn;
    if (l != login_was && !login_set(l, path)) {
        [self fail:@"Settings saved, but the login item could not be changed."];
        return;
    }
    if (r == SETTINGS_NOT_APPLIED) {
        [self fail:str(settings_message(r))];
        return;
    }
    [window close];
}
- (void)show:(NSNotification *)note
{
    (void)note;
    [NSApp activateIgnoringOtherApps:YES];
    [window makeKeyAndOrderFront:nil];
}
- (void)windowWillClose:(NSNotification *)note
{
    (void)note;
    [NSApp terminate:nil];
}
@end

static void
build_main_menu(void)
{
    NSMenu *bar = [[[NSMenu alloc] init] autorelease];
    NSMenu *app = [[[NSMenu alloc] initWithTitle:@"Curuk"] autorelease];
    [app addItemWithTitle:@"Quit Curuk Settings" action:@selector(terminate:) keyEquivalent:@"q"];
    NSMenu *edit = [[[NSMenu alloc] initWithTitle:@"Edit"] autorelease];
    [edit addItemWithTitle:@"Undo" action:@selector(undo:) keyEquivalent:@"z"];
    [[edit addItemWithTitle:@"Redo" action:@selector(redo:) keyEquivalent:@"z"]
        setKeyEquivalentModifierMask:NSEventModifierFlagCommand | NSEventModifierFlagShift];
    [edit addItem:[NSMenuItem separatorItem]];
    [edit addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
    [edit addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
    [edit addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
    [edit addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
    NSMenu *win = [[[NSMenu alloc] initWithTitle:@"Window"] autorelease];
    [win addItemWithTitle:@"Close" action:@selector(performClose:) keyEquivalent:@"w"];
    NSMenu *menus[] = { app, edit, win };
    for (int i = 0; i < 3; i++) {
        NSMenuItem *it = [bar addItemWithTitle:[menus[i] title] action:NULL keyEquivalent:@""];
        [it setSubmenu:menus[i]];
    }
    [NSApp setMainMenu:bar];
}

int
macos_settings_run(const char *config_path)
{
    if (!config_path) {
        fprintf(stderr, "curuk: no config path (HOME unset)\n");
        return 1;
    }
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    /* One window: a second `curuk settings` raises the first and exits. */
    NSString *lock = [NSTemporaryDirectory() stringByAppendingPathComponent:@"curuk-settings.lock"];
    int fd = open(lock.fileSystemRepresentation, O_RDWR | O_CREAT, 0600);
    if (fd >= 0)
        fcntl(fd, F_SETFD, FD_CLOEXEC); /* O_CLOEXEC is 10.7+ */
    if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) != 0) {
        [[NSDistributedNotificationCenter defaultCenter] postNotificationName:SETTINGS_SHOW_NOTE
                                                                       object:nil
                                                                     userInfo:nil
                                                           deliverImmediately:YES];
        close(fd);
        [pool drain];
        return 0;
    }
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    build_main_menu();

    CurukSettings *s = [[CurukSettings alloc] init];
    s->path = config_path;
    config_defaults(&s->cfg);
    if (access(config_path, R_OK) == 0 && !config_load(&s->cfg, config_path))
        LOG_WARN("config %s has errors; the window shows what could be read", config_path);
    [s build];
    [[NSDistributedNotificationCenter defaultCenter] addObserver:s
                                                        selector:@selector(show:)
                                                            name:SETTINGS_SHOW_NOTE
                                                          object:nil];
    [s show:nil];
    [NSApp run]; /* closing the window terminates; the lock goes with the process */
    [pool drain];
    return 0;
}
