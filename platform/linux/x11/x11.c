/*
 * platform/linux/x11/x11.c - Linux/BSD X11 backend
 */
#define _POSIX_C_SOURCE 200809L
#ifdef __OpenBSD__
#define _BSD_SOURCE /* pledge, unveil */
#endif

#include "curuk.h"
#include "config.h"
#include "hotkey.h"
#include "ipc.h"
#include "log.h"
#include "panel.h"
#include "platform_draw.h"
#include "../platform.h"
#include "../shell_xdg.h"
#include "shell.h"

#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/XKBlib.h>
#include <locale.h>
#include "../label_font.h"
#include "../xkb_names.h"
#include <X11/extensions/XTest.h>
#include <X11/extensions/Xinerama.h>
#include <X11/extensions/shape.h>
#include <cairo.h>
#include <cairo-xlib.h>

#include <errno.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <strings.h>
#include <time.h>

static Display *dpy;
static int screen;
static Window root;
static Window overlay;
static cairo_surface_t *surface;
static cairo_t *cr;
static int width, height;
static bool running = true;
static bool grabbed;
static KeyCode open_keycode;
static unsigned open_modmask;
static void (*open_cb)(void *);
static void *open_ud;
static int grab_failed;
/* A held open chord auto-repeats; only a fresh press may toggle. Closing waits
   for the release, the last event the keyboard grab still delivers. */
static bool open_held, close_on_release;
static KeyCode dismiss_code; /* Esc still down: keep its repeats out of the app */

static void x11_mouse_position(Point *p);
static void x11_screen_bounds(Point at, Rect *r);

static int
x_error_default(Display *d, XErrorEvent *ev)
{
    char buf[128];
    XGetErrorText(d, ev->error_code, buf, sizeof buf);
    LOG_WARN("X error: %s (request %u)", buf, ev->request_code);
    return 0;
}

static void
set_argb(cairo_t *c, uint32_t argb)
{
    cairo_set_source_rgba(c,
        ((argb >> 16) & 0xFF) / 255.0, ((argb >> 8) & 0xFF) / 255.0,
        (argb & 0xFF) / 255.0, ((argb >> 24) & 0xFF) / 255.0);
}

/* Without a compositor alpha is ignored and the overlay would hide the screen,
   so the window is shaped to the marks: a first panel_draw() pass collects
   their boxes, a second one paints. */
static bool composited = true;
static XRectangle marks[96];
static int mark_count = -1; /* -1: painting, not collecting */

static void add_mark(double x0, double y0, double x1, double y1)
{
    if (mark_count >= (int)(sizeof marks / sizeof *marks)) return;
    short x = (short)floor(x0), y = (short)floor(y0);
    marks[mark_count++] = (XRectangle){ x, y, (unsigned short)(ceil(x1) - x),
                                        (unsigned short)(ceil(y1) - y) };
}

static void x11_fill(Rect r, uint32_t a)
{
    if (!cr) return;
    if (mark_count >= 0) { add_mark(r.x, r.y, r.x + r.w, r.y + r.h); return; }
    set_argb(cr, a);
    cairo_rectangle(cr, r.x, r.y, r.w, r.h);
    cairo_fill(cr);
}

static void x11_rect(Rect r, uint32_t a, double line)
{
    if (!cr) return;
    if (mark_count >= 0) {
        double h = line / 2, x1 = r.x + r.w, y1 = r.y + r.h;
        add_mark(r.x - h, r.y - h, x1 + h, r.y + h);
        add_mark(r.x - h, y1 - h, x1 + h, y1 + h);
        add_mark(r.x - h, r.y - h, r.x + h, y1 + h);
        add_mark(x1 - h, r.y - h, x1 + h, y1 + h);
        return;
    }
    set_argb(cr, a);
    cairo_set_line_width(cr, line);
    cairo_rectangle(cr, r.x, r.y, r.w, r.h);
    cairo_stroke(cr);
}

static void x11_text(double x, double y, const char *text, uint32_t a, double size)
{
    if (!cr || mark_count >= 0) return; /* text sits on a filled label */
    set_argb(cr, a);
    cairo_select_font_face(cr, "Monospace", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, size);
    cairo_move_to(cr, x, y);
    cairo_show_text(cr, text);
}

static Visual *argb_visual(Colormap *cmap_out)
{
    XVisualInfo vinfo;
    if (XMatchVisualInfo(dpy, screen, 32, TrueColor, &vinfo)) {
        *cmap_out = XCreateColormap(dpy, root, vinfo.visual, AllocNone);
        return vinfo.visual;
    }
    *cmap_out = DefaultColormap(dpy, screen);
    return DefaultVisual(dpy, screen);
}

static void overlay_create(void)
{
    Colormap cmap;
    Visual *vis = argb_visual(&cmap);
    width = DisplayWidth(dpy, screen);
    height = DisplayHeight(dpy, screen);
    XSetWindowAttributes attrs;
    attrs.colormap = cmap;
    attrs.border_pixel = 0;
    attrs.background_pixel = 0;
    attrs.override_redirect = True;
    attrs.event_mask = ExposureMask;
    unsigned long mask = CWColormap | CWBorderPixel | CWBackPixel | CWOverrideRedirect | CWEventMask;
    overlay = XCreateWindow(dpy, root, 0, 0, (unsigned)width, (unsigned)height,
                            0, 32, InputOutput, vis, mask, &attrs);
    Atom state = XInternAtom(dpy, "_NET_WM_STATE", False);
    Atom above = XInternAtom(dpy, "_NET_WM_STATE_ABOVE", False);
    Atom type = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False);
    Atom notif = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_NOTIFICATION", False);
    XChangeProperty(dpy, overlay, state, XA_ATOM, 32, PropModeReplace, (unsigned char *)&above, 1);
    XChangeProperty(dpy, overlay, type, XA_ATOM, 32, PropModeReplace, (unsigned char *)&notif, 1);
    XShapeCombineRectangles(dpy, overlay, ShapeInput, 0, 0, NULL, 0, ShapeSet, 0);
    surface = cairo_xlib_surface_create(dpy, overlay, vis, width, height);
    cr = cairo_create(surface);
    XSync(dpy, False);
}

/* Last display rect from the core; Expose redraws reuse it. */
static Rect panel_screen;

static Rect painted; /* panel_extent() of the last draw */

static void overlay_draw(bool full)
{
    if (!overlay || !cr) return;
    Rect now = panel_extent(), r = full ? panel_screen : rect_union(painted, now);
    painted = now;
    if (!composited) {
        mark_count = 0;
        panel_draw(panel_screen);
        XShapeCombineRectangles(dpy, overlay, ShapeBounding, 0, 0, marks, mark_count, ShapeSet, Unsorted);
        mark_count = -1;
    }
    cairo_save(cr);
    if (full) {
        cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
        cairo_paint(cr);
    }
    double x0 = floor(r.x), y0 = floor(r.y);
    cairo_rectangle(cr, x0, y0, ceil(r.x + r.w) - x0, ceil(r.y + r.h) - y0);
    cairo_clip(cr);
    cairo_push_group(cr); /* the window never shows a half-drawn frame */
    set_argb(cr, (uint32_t)PANEL_SCRIM_ALPHA << 24);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    panel_draw(panel_screen);
    cairo_pop_group_to_source(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_paint(cr);
    cairo_restore(cr);
    cairo_surface_flush(surface);
    XFlush(dpy);
}

static void x11_panel_acquire(void)
{
    if (grabbed) return;
    /* A window manager shortcut that runs `curuk panel` holds the keyboard until
       its keys are up, so wait for that. */
    int ret = GrabFrozen;
    for (int tries = 0; tries < 100; tries++) {
        ret = XGrabKeyboard(dpy, root, False, GrabModeAsync, GrabModeAsync, CurrentTime);
        if (ret == GrabSuccess) {
            grabbed = true;
            return;
        }
        poll(NULL, 0, 10);
    }
    /* Without the grab the grid could not be typed into or dismissed. */
    LOG_WARN("XGrabKeyboard failed: %d", ret);
    curuk_notify("Curuk cannot open the grid", "Another program is holding the keyboard.");
    panel_close();
}

static void x11_panel_release(void)
{
    if (!grabbed || dismiss_code) return;
    XUngrabKeyboard(dpy, CurrentTime);
    grabbed = false;
}

static void x11_panel_show(Rect bounds)
{
    panel_screen = bounds;
    if (!overlay) overlay_create();
    char cm[32];
    snprintf(cm, sizeof cm, "_NET_WM_CM_S%d", screen);
    composited = XGetSelectionOwner(dpy, XInternAtom(dpy, cm, False)) != None;
    if (composited)
        XShapeCombineMask(dpy, overlay, ShapeBounding, 0, 0, None, ShapeSet);
    XMapRaised(dpy, overlay);
    XRaiseWindow(dpy, overlay);
    overlay_draw(true);
    XFlush(dpy);
}

static void x11_panel_hide(void)
{
    if (overlay) XUnmapWindow(dpy, overlay);
    XFlush(dpy);
}

static void x11_panel_draw(Rect rect)
{
    panel_screen = rect;
    overlay_draw(false);
}

#define FRAME_MS 8
static bool animating;
static double frame_at; /* ms */

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void x11_panel_animate(bool on)
{
    animating = on;
    frame_at = now_ms();
}

/* Move one frame when it is due; returns the poll timeout until the next. */
static int glide_step(void)
{
    double now = now_ms(), dt = now - frame_at;
    if (animating && dt >= FRAME_MS) {
        frame_at = now;
        panel_tick(dt / 1000);
        XSync(dpy, False); /* a slow server must not queue frames past the release */
        dt = 0;
    }
    return animating ? (int)ceil(FRAME_MS - dt) : -1;
}

static bool x11_panel_frontmost(void)
{
    return grabbed;
}

static void x11_screen_bounds(Point at, Rect *r)
{
    if (!r) return;
    if (XineramaIsActive(dpy)) {
        int count = 0;
        XineramaScreenInfo *screens = XineramaQueryScreens(dpy, &count);
        if (screens && count > 0) {
            int pick = 0;
            double best = -1;
            for (int i = 0; i < count; i++) {
                double x0 = screens[i].x_org, x1 = x0 + screens[i].width;
                double y0 = screens[i].y_org, y1 = y0 + screens[i].height;
                double dx = at.x < x0 ? x0 - at.x : at.x >= x1 ? at.x - x1 + 1 : 0;
                double dy = at.y < y0 ? y0 - at.y : at.y >= y1 ? at.y - y1 + 1 : 0;
                if (best < 0 || dx * dx + dy * dy < best) { best = dx * dx + dy * dy; pick = i; }
            }
            *r = (Rect){ screens[pick].x_org, screens[pick].y_org,
                         screens[pick].width, screens[pick].height };
            XFree(screens);
            return;
        }
        if (screens) XFree(screens);
    }
    *r = (Rect){ 0, 0, DisplayWidth(dpy, screen), DisplayHeight(dpy, screen) };
}

static int x11_screens(Rect *out, int max)
{
    int count = 0, n = 0;
    XineramaScreenInfo *heads = XineramaIsActive(dpy) ? XineramaQueryScreens(dpy, &count) : NULL;
    for (; heads && n < count && n < max; n++)
        out[n] = (Rect){ heads[n].x_org, heads[n].y_org, heads[n].width, heads[n].height };
    if (heads) XFree(heads);
    return n;
}

static void x11_mouse_move(double x, double y)
{
    XTestFakeMotionEvent(dpy, screen, (int)x, (int)y, 0);
    XFlush(dpy);
}

static void x11_mouse_position(Point *p)
{
    Window rr, child;
    int rx = 0, ry = 0, wx = 0, wy = 0;
    unsigned mask = 0;
    if (!p) return;
    if (!XQueryPointer(dpy, root, &rr, &child, &rx, &ry, &wx, &wy, &mask))
        *p = (Point){ 0, 0 };
    else
        *p = (Point){ rx, ry };
}

static unsigned int xtest_button(MouseBtn b)
{
    switch (b) {
    case MOUSE_RIGHT: return Button3;
    case MOUSE_MIDDLE: return Button2;
    default: return Button1;
    }
}

static void x11_mouse_click(MouseBtn b, double x, double y)
{
    unsigned int button = xtest_button(b);
    XTestFakeMotionEvent(dpy, screen, (int)x, (int)y, 0);
    XTestFakeButtonEvent(dpy, button, True, 0);
    XTestFakeButtonEvent(dpy, button, False, 0);
    XFlush(dpy);
}

static void x11_mouse_dclick(double x, double y)
{
    XTestFakeMotionEvent(dpy, screen, (int)x, (int)y, 0);
    for (int i = 0; i < 2; i++) {
        XTestFakeButtonEvent(dpy, Button1, True, 0);
        XTestFakeButtonEvent(dpy, Button1, False, 0);
    }
    XFlush(dpy);
}

static bool x11_mouse_drag(double x0, double y0, double x1, double y1)
{
    bool ok = XTestFakeMotionEvent(dpy, screen, (int)x0, (int)y0, 0);
    bool pressed = ok && XTestFakeButtonEvent(dpy, Button1, True, 0);
    if (pressed && !XTestFakeMotionEvent(dpy, screen, (int)x1, (int)y1, 0))
        ok = false;
    XFlush(dpy);
    /* Release whenever the press may have been sent, including after a
       mid-way failure, so the button is never left down. */
    if (pressed) {
        if (!XTestFakeButtonEvent(dpy, Button1, False, 0))
            ok = false;
        XFlush(dpy);
    }
    return ok;
}

/* Applications scroll sideways when Shift is held, so lift it for the wheel. */
static void
fake_shift(const KeyCode code[2], const bool down[2], Bool press)
{
    for (int i = 0; i < 2; i++)
        if (down[i])
            XTestFakeKeyEvent(dpy, code[i], press, 0);
}

static void x11_mouse_scroll(double dx, double dy)
{
    char keys[32];
    XQueryKeymap(dpy, keys);
    const KeyCode shift[2] = { XKeysymToKeycode(dpy, XK_Shift_L), XKeysymToKeycode(dpy, XK_Shift_R) };
    bool down[2];
    for (int i = 0; i < 2; i++)
        down[i] = shift[i] && (keys[shift[i] / 8] >> (shift[i] % 8) & 1);
    fake_shift(shift, down, False);
    int ny = (int)dy, nx = (int)dx;
    for (int i = 0; i < ny; i++) {
        XTestFakeButtonEvent(dpy, Button5, True, 0);
        XTestFakeButtonEvent(dpy, Button5, False, 0);
    }
    for (int i = 0; i > ny; i--) {
        XTestFakeButtonEvent(dpy, Button4, True, 0);
        XTestFakeButtonEvent(dpy, Button4, False, 0);
    }
    for (int i = 0; i < nx; i++) {
        XTestFakeButtonEvent(dpy, 7u, True, 0);
        XTestFakeButtonEvent(dpy, 7u, False, 0);
    }
    for (int i = 0; i > nx; i--) {
        XTestFakeButtonEvent(dpy, 6u, True, 0);
        XTestFakeButtonEvent(dpy, 6u, False, 0);
    }
    fake_shift(shift, down, True);
    XFlush(dpy);
}

static int
x11_error_grab(Display *d, XErrorEvent *ev)
{
    (void)d;
    if (ev->error_code == BadAccess)
        grab_failed = 1;
    return 0;
}

static char us_of_code[256]; /* US character at each keycode's position, or 0 */

static void load_key_positions(void)
{
    memset(us_of_code, 0, sizeof us_of_code);
    XkbDescPtr desc = XkbGetMap(dpy, 0, XkbUseCoreKbd);
    if (!desc) return;
    if (XkbGetNames(dpy, XkbKeyNamesMask, desc) == Success && desc->names && desc->names->keys)
        for (int code = desc->min_key_code; code <= desc->max_key_code; code++)
            us_of_code[code] = (char)xkb_name_to_us(desc->names->keys[code].name);
    XkbFreeKeyboard(desc, XkbAllComponentsMask, True);
}

static KeyCode code_of_us(char us)
{
    for (int code = 1; code < 256; code++)
        if (us && us_of_code[code] == us) return (KeyCode)code;
    return 0;
}

static int label_group; /* active layout, read once per open in x11_panel_scope() */

static bool x11_key_label(char us, char out[CURUK_LABEL_MAX])
{
    KeyCode code = code_of_us(us);
    if (!code) return false;
    KeySym ks = XkbKeycodeToKeysym(dpy, code, label_group, 0);
    int extra = 0;
    int n = XkbTranslateKeySym(dpy, &ks, 0, out, CURUK_LABEL_MAX - 1, &extra);
    if (n <= 0 || extra || (unsigned char)out[0] <= ' ') return false;
    out[n] = '\0';
    return label_font_has(out);
}

static bool
parse_open_key(const char *keys, unsigned *mods_out, KeyCode *code_out)
{
    Hotkey hk;
    if (!hotkey_parse(keys, &hk)) return false;
    KeySym ks = (KeySym)hk.key; /* printable ASCII equals its keysym */
    if (hk.key >= HOTKEY_F1) ks = XK_F1 + (KeySym)(hk.key - HOTKEY_F1);
    else switch (hk.key) {
    case 0: ks = XStringToKeysym(hk.name); break;
    case '\r': ks = XK_Return; break;
    case '\t': ks = XK_Tab; break;
    case 27: ks = XK_Escape; break;
    case 127: ks = XK_BackSpace; break;
    case 0x81: ks = XK_Up; break;
    case 0x82: ks = XK_Down; break;
    case 0x83: ks = XK_Left; break;
    case 0x84: ks = XK_Right; break;
    case KEY_PAGE_UP: ks = XK_Prior; break;
    case KEY_PAGE_DOWN: ks = XK_Next; break;
    default: break;
    }
    if (ks == NoSymbol) return false;
    KeyCode kc = XKeysymToKeycode(dpy, ks);
    /* A character the layout lacks, or only prints shifted: its US position. */
    KeyCode position = hk.key > ' ' && hk.key < 127 ? code_of_us((char)hk.key) : 0;
    if (position && (!kc || XkbKeycodeToKeysym(dpy, kc, 0, 0) != ks)) kc = position;
    if (!kc)
        return false;
    *mods_out = (hk.mods & HOTKEY_CTRL ? ControlMask : 0) | (hk.mods & HOTKEY_ALT ? Mod1Mask : 0) |
        (hk.mods & HOTKEY_SHIFT ? ShiftMask : 0) | (hk.mods & HOTKEY_SUPER ? Mod4Mask : 0);
    *code_out = kc;
    return true;
}

static bool
x11_hotkey_register(const char *keys, void (*cb)(void *), void *ud)
{
    if (!keys || !keys[0] || !cb)
        return false;
    unsigned mods = 0;
    KeyCode kc = 0;
    if (!parse_open_key(keys, &mods, &kc))
        return false;
    static const unsigned extras[] = { 0, LockMask, Mod2Mask, LockMask | Mod2Mask };
    XSync(dpy, False);
    grab_failed = 0;
    XSetErrorHandler(x11_error_grab);
    for (int i = 0; i < 4; i++)
        XGrabKey(dpy, kc, mods | extras[i], root, True, GrabModeAsync, GrabModeAsync);
    XSync(dpy, False);
    XSetErrorHandler(x_error_default);
    if (grab_failed) {
        for (int i = 0; i < 4; i++)
            XUngrabKey(dpy, kc, mods | extras[i], root);
        return false;
    }
    open_keycode = kc;
    open_modmask = mods;
    open_cb = cb;
    open_ud = ud;
    return true;
}

static void
x11_hotkey_unregister_all(void)
{
    if (!open_keycode) return;
    static const unsigned extras[] = { 0, LockMask, Mod2Mask, LockMask | Mod2Mask };
    for (int i = 0; i < 4; i++)
        XUngrabKey(dpy, open_keycode, open_modmask | extras[i], root);
    open_keycode = 0;
    open_cb = NULL;
}

static void x11_open_callback(void *ud);

/* On failure no key is bound; the caller rebinds the old one. */
static bool
x11_rebind(const char *keys)
{
    x11_hotkey_unregister_all();
    return !keys[0] || x11_hotkey_register(keys, x11_open_callback, NULL);
}

static bool x11_panel_scope(CurukScope *scope)
{
    if (!scope) return false;
    memset(scope, 0, sizeof *scope);
    XkbStateRec state = {0};
    XkbGetState(dpy, XkbUseCoreKbd, &state);
    label_group = state.group;
    Atom active = XInternAtom(dpy, "_NET_ACTIVE_WINDOW", True);
    Window window = None;
    if (active != None) {
        Atom actual;
        int format;
        unsigned long count, remaining;
        unsigned char *value = NULL;
        if (XGetWindowProperty(dpy, root, active, 0, 1, False, XA_WINDOW, &actual, &format,
                               &count, &remaining, &value) == Success &&
            actual == XA_WINDOW && format == 32 && count == 1 && value)
            window = *(Window *)value;
        if (value) XFree(value);
    }
    if (!window) {
        int revert;
        XGetInputFocus(dpy, &window, &revert);
        if (window == PointerRoot || window == None || window == root)
            return false;
    }
    XClassHint hint = {0};
    if (!XGetClassHint(dpy, window, &hint)) {
        for (int i = 0; i < 12 && window != None && window != root; i++) {
            if (XGetClassHint(dpy, window, &hint)) break;
            Window rr, parent, *children = NULL;
            unsigned count = 0;
            if (!XQueryTree(dpy, window, &rr, &parent, &children, &count)) {
                window = None;
                break;
            }
            if (children) XFree(children);
            window = parent;
        }
    }
    const char *name = hint.res_class ? hint.res_class : hint.res_name;
    scope->excluded = config_is_excluded_app(&g_cfg, name);
    int n = name && !scope->excluded
        ? snprintf(scope->app, sizeof scope->app, "x11:%s", name) : -1;
    if (hint.res_name) XFree(hint.res_name);
    if (hint.res_class) XFree(hint.res_class);
    if (n <= 0 || (size_t)n >= sizeof scope->app)
        return false;
    XWindowAttributes attrs;
    int x = 0, y = 0;
    Window child;
    if (!XGetWindowAttributes(dpy, window, &attrs) || attrs.map_state != IsViewable ||
        !XTranslateCoordinates(dpy, window, root, 0, 0, &x, &y, &child))
        return false;
    scope->x = x;
    scope->y = y;
    scope->w = attrs.width;
    scope->h = attrs.height;
    scope->identity = window;
    scope->pid = 0;
    Atom pid_atom = XInternAtom(dpy, "_NET_WM_PID", True);
    if (pid_atom != None) {
        Atom actual;
        int format;
        unsigned long count, remaining;
        unsigned char *value = NULL;
        if (XGetWindowProperty(dpy, window, pid_atom, 0, 1, False, XA_CARDINAL,
                               &actual, &format, &count, &remaining, &value) == Success &&
            format == 32 && count == 1 && value)
            scope->pid = (unsigned long)*(unsigned long *)value;
        if (value) XFree(value);
    }
    /* _NET_WM_PID is optional: pid 0 is accepted with the stable window id. */
    return true;
}

static void x11_quit(void) { running = false; }

static int xkey_to_panel(KeySym ks, unsigned int state, unsigned int code)
{
    switch (ks) {
    case XK_Escape: return 27;
    case XK_Return: case XK_KP_Enter: return '\r';
    case XK_BackSpace: case XK_Delete: return 127;
    case XK_Tab: case XK_ISO_Left_Tab: return '\t';
    case XK_Up: return 0x81;
    case XK_Down: return 0x82;
    case XK_Left: return 0x83;
    case XK_Right: return 0x84;
    case XK_Prior: return KEY_PAGE_UP;
    case XK_Next: return KEY_PAGE_DOWN;
    case XK_space: case XK_KP_Space: return ' ';
    default: break;
    }
    if (code < 256 && us_of_code[code]) return us_of_code[code];
    /* No known position (virtual keyboards): go by the character. */
    if (ks >= XK_a && ks <= XK_z) {
        bool shift = (state & ShiftMask) != 0;
        return shift ? (int)(ks - XK_a + 'A') : (int)(ks - XK_a + 'a');
    }
    if (ks >= XK_A && ks <= XK_Z) return (int)(ks - XK_A + 'A');
    if (ks > XK_space && ks <= XK_asciitilde) return (int)ks; /* keysym == ASCII */
    if (ks >= XK_KP_0 && ks <= XK_KP_9) return (int)(ks - XK_KP_0 + '0');
    return 0;
}

static void dispatch_xevent(XEvent *ev)
{
    switch (ev->type) {
    case KeyPress: {
        if (open_cb && ev->xkey.keycode == open_keycode &&
            (ev->xkey.state & ~(LockMask | Mod2Mask)) == open_modmask) {
            if (g_mode == MODE_PANEL) {
                if (!open_held) close_on_release = true;
                break;
            }
            open_held = true;
            close_on_release = false;
            open_cb(open_ud);
            break;
        }
        if (g_mode != MODE_PANEL) {
            KeyCode code = (KeyCode)ev->xkey.keycode;
            if (!dismiss_code || code == dismiss_code) break;
            /* Next key typed before Esc came up: it belongs to the app. */
            dismiss_code = 0;
            x11_panel_release();
            if (!IsModifierKey(XLookupKeysym(&ev->xkey, 0))) {
                XTestFakeKeyEvent(dpy, code, False, 0); /* a key still down cannot be pressed */
                XTestFakeKeyEvent(dpy, code, True, 0);
                XTestFakeKeyEvent(dpy, code, False, 0);
            }
            XFlush(dpy);
            break;
        }
        KeySym ks;
        char text[8];
        XLookupString(&ev->xkey, text, sizeof text, &ks, NULL);
        int key = xkey_to_panel(ks, ev->xkey.state & (ShiftMask | LockMask), ev->xkey.keycode);
        dismiss_code = key == 27 ? (KeyCode)ev->xkey.keycode : 0;
        if (key) panel_key(key | (ev->xkey.state & ShiftMask ? KEY_SHIFT : 0));
        break;
    }
    case MappingNotify:
        XRefreshKeyboardMapping(&ev->xmapping);
        load_key_positions();
        break;
    case KeyRelease:
        if (animating)
            panel_key_up(xkey_to_panel(XLookupKeysym(&ev->xkey, 0), 0, ev->xkey.keycode));
        if (dismiss_code && ev->xkey.keycode == dismiss_code) {
            dismiss_code = 0;
            if (g_mode != MODE_PANEL) {
                x11_panel_release();
                XFlush(dpy);
            }
        }
        if (ev->xkey.keycode != open_keycode) break;
        open_held = false;
        if (close_on_release && g_mode == MODE_PANEL && open_cb) open_cb(open_ud);
        close_on_release = false;
        break;
    case Expose:
        if (ev->xexpose.count == 0) overlay_draw(true);
        break;
    default: break;
    }
}

static void x11_run(void);

static void
x11_open_callback(void *ud)
{
    (void)ud;
    panel_open();
}


static struct platform_ops x11_ops = {
    .mouse_move = x11_mouse_move,
    .mouse_position = x11_mouse_position,
    .mouse_click = x11_mouse_click,
    .mouse_dclick = x11_mouse_dclick,
    .mouse_scroll = x11_mouse_scroll,
    .mouse_drag = x11_mouse_drag,
    .panel_acquire = x11_panel_acquire,
    .panel_release = x11_panel_release,
    .panel_show = x11_panel_show,
    .key_label = x11_key_label,
    .panel_hide = x11_panel_hide,
    .panel_draw = x11_panel_draw,
    .panel_animate = x11_panel_animate,
    .panel_frontmost = x11_panel_frontmost,
    .panel_scope = x11_panel_scope,
    .run = x11_run,
    .quit = x11_quit,
    .screen_bounds = x11_screen_bounds,
    .screens = x11_screens,
    .rebind = x11_rebind,
    .notify = xdg_shell_notify,
    .tray_show = xdg_shell_tray_show,
};

static void x11_run(void)
{
    int xfd = ConnectionNumber(dpy);
    int ipcfd = ipc_server_fd();
    struct pollfd fds[2] = { { -1, 0, 0 }, { -1, 0, 0 } };
    int nfds = 1;
    fds[0].fd = xfd;
    fds[0].events = POLLIN;
    fds[1].fd = -1;
    if (ipcfd >= 0) {
        fds[1].fd = ipcfd;
        fds[1].events = POLLIN;
        nfds = 2;
    }
    while (running) {
        while (XPending(dpy)) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            dispatch_xevent(&ev);
        }
        int timeout = glide_step();
        if (XPending(dpy)) continue; /* read during the step; poll cannot see it */
        int ret = poll(fds, (nfds_t)nfds, timeout);
        if (ret < 0) {
            if (errno == EINTR) continue;
            LOG_ERR("poll: %s", strerror(errno));
            break;
        }
        if (fds[0].revents & POLLIN) {
            XEvent ev;
            while (XPending(dpy)) {
                XNextEvent(dpy, &ev);
                dispatch_xevent(&ev);
            }
        }
        if (nfds > 1 && (fds[1].revents & (POLLIN | POLLERR | POLLHUP)))
            ipc_dispatch();
    }
}

#if defined(__OpenBSD__) && !defined(CURUK_WITH_GTK)
/* From here on: read files, talk to X and IPC clients, remove our socket. wpath
   stays because fontconfig tries to write its cache; unveil makes that fail
   instead of killing us. The GTK build starts programs and is left alone. */
static void
sandbox(void)
{
    if (unveil("/", "r") == 0 && unveil(ipc_endpoint(), "rwc") == 0 && unveil(NULL, NULL) == 0 &&
        pledge("stdio rpath wpath cpath unix", NULL) == 0)
        return;
    LOG_ERR("sandbox: %s", strerror(errno));
    exit(1);
}
#endif

void platform_init_x11(int argc, char **argv)
{
    (void)argc; (void)argv;
    dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "curuk: cannot open display '%s'\n",
                getenv("DISPLAY") ? getenv("DISPLAY") : "(none)");
        exit(1);
    }
    XSetErrorHandler(x_error_default);
    setlocale(LC_CTYPE, ""); /* key labels come out in the locale's encoding */
    load_key_positions();
    XkbSetDetectableAutoRepeat(dpy, True, NULL); /* repeats send no KeyRelease */
    screen = DefaultScreen(dpy);
    root = RootWindow(dpy, screen);
    int ev, err, maj, min;
    if (!XTestQueryExtension(dpy, &ev, &err, &maj, &min)) {
        fprintf(stderr, "curuk: XTest extension not available\n");
        exit(1);
    }
    int shape_ev, shape_err;
    if (!XShapeQueryExtension(dpy, &shape_ev, &shape_err))
        LOG_WARN("XShape extension not available");
    g_ops = &x11_ops;
    platform_draw_set(x11_fill, x11_rect, x11_text);
    {
        /* X11 coordinates are device pixels; Xft.dpi is the desktop's HiDPI knob. */
        const char *dpi = XGetDefault(dpy, "Xft", "dpi");
        if (dpi) {
            platform_draw_set_scale(atof(dpi) / 96.0);
            LOG_INFO("Xft.dpi %s: grid labels scaled %.2fx", dpi, platform_draw_scale());
        }
    }
    if (!g_cfg.kb_open[0]) {
        LOG_WARN("keybindings.open is empty — daemon hotkey disabled; use `curuk panel`");
    } else if (!x11_hotkey_register(g_cfg.kb_open, x11_open_callback, NULL)) {
        LOG_WARN("could not register X11 open hotkey '%s' (already grabbed or unknown); "
                 "use `curuk panel` or change [keybindings] open", g_cfg.kb_open);
    }
    if (!g_cfg.kb_open[0] || !open_keycode)
        LOG_INFO("curuk %s ready (Linux/X11) — open via `curuk panel`", CURUK_VERSION);
    else
        LOG_INFO("curuk %s ready (Linux/X11) — open hotkey: %s, or `curuk panel`",
                 CURUK_VERSION, g_cfg.kb_open);
    xdg_shell_start();
    if (g_cfg.kb_open[0] && !open_keycode)
        curuk_notify("Curuk hotkey unavailable", "Another app holds it. Change it in Curuk Settings.");
#if defined(__OpenBSD__) && !defined(CURUK_WITH_GTK)
    sandbox();
#endif
    x11_run();
    xdg_shell_stop();
    x11_hotkey_unregister_all();
    if (cr) { cairo_destroy(cr); cr = NULL; }
    if (surface) { cairo_surface_destroy(surface); surface = NULL; }
    if (overlay) { XDestroyWindow(dpy, overlay); overlay = 0; }
    XCloseDisplay(dpy);
}

#ifndef CURUK_LINUX_DISPATCH
void platform_init(int argc, char **argv)
{
    platform_init_x11(argc, argv);
}
#endif
