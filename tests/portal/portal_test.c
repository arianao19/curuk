#define _POSIX_C_SOURCE 200809L

#include "curuk.h"
#include "log.h"
#include "wayland_internal.h"

#include <gio/gio.h>
#include <glib.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

Output g_test_output;
Output *g_outputs = &g_test_output;
Portal *g_portal;
struct wl_display *g_display;
struct wl_registry *g_registry;
struct wl_compositor *g_compositor;
struct wl_shm *g_shm;
struct wl_seat *g_seat;
struct wl_keyboard *g_keyboard;
struct zwlr_layer_shell_v1 *g_layer_shell;
struct zwlr_virtual_pointer_manager_v1 *g_vpm;
struct zwlr_virtual_pointer_v1 *g_vptr;
struct xdg_wm_base *g_xdg_wm_base;
struct xkb_context *g_xkb_ctx;
struct xkb_keymap *g_xkb_keymap;
struct xkb_state *g_xkb_state;
Output *g_active_output;
Overlay g_overlay;
bool g_running;
Point g_cursor;

void overlay_destroy(void) {}
void buffer_free(ShmBuffer *b) { (void)b; }
void wayland_cleanup(void) {}

static int failures;

static void
check(bool ok, const char *what)
{
    printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static void
pump(Portal *p, int ms)
{
    for (int i = 0; i < ms; i += 10) {
        portal_dispatch(p);
        g_usleep(10000);
    }
}

static int
log_count(const char *needle)
{
    const char *path = getenv("MOCK_LOG");
    if (!path) return 0;
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[512];
    int n = 0;
    while (fgets(line, sizeof line, f))
        if (strstr(line, needle)) n++;
    fclose(f);
    return n;
}

/* Explicit revocation trigger: ask the mock to emit Session.Closed on demand
   so the revoke scenario never races a timer. */
static bool
trigger_revoke(void)
{
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    if (!bus) return false;
    GVariant *reply = g_dbus_connection_call_sync(
        bus, "org.freedesktop.portal.Desktop",
        "/org/freedesktop/portal/desktop",
        "org.freedesktop.portal.Mock", "RevokeSession",
        NULL, NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL, NULL);
    bool ok = reply != NULL;
    if (reply) g_variant_unref(reply);
    g_object_unref(bus);
    return ok;
}

/* Pump the portal's default context until revoked or the budget runs out. */
static bool
pump_for_revoked(Portal *p, int ms)
{
    for (int i = 0; i < ms; i += 10) {
        portal_dispatch(p);
        if (portal_revoked(p)) return true;
        g_usleep(10000);
    }
    portal_dispatch(p);
    return portal_revoked(p);
}

int
main(void)
{
    const char *mode = getenv("MOCK_MODE");
    if (!mode) mode = "success";
    bool kde = strcmp(mode, "kde") == 0; /* KWin: same 2x output, layer-shell present */
    bool hidpi = kde || strcmp(mode, "hidpi") == 0;
    bool scaled = strcmp(mode, "hidpi") == 0 || strcmp(mode, "scaled") == 0;
    bool expect_ok = hidpi || scaled || strcmp(mode, "success") == 0 || strcmp(mode, "revoke") == 0;

    g_test_output.x = 0;
    g_test_output.y = 0;
    g_test_output.w = 1280;
    g_test_output.h = 800;
    g_test_output.mode_w = hidpi ? 2560 : 0;
    g_test_output.mode_h = hidpi ? 1600 : 0;
    g_test_output.configured = true;
    g_layer_shell = kde ? (struct zwlr_layer_shell_v1 *)&g_test_output : NULL;

    Portal *p = portal_create();
    check(p != NULL, "portal_create");
    if (!p) return 1;
    bool started = portal_start(p);
    check(started == expect_ok, expect_ok ? "start succeeds" : "start fails closed");
    if (expect_ok) {
        /* Drain queued D-Bus traffic so the submit counters below reflect the
           requests actually observed by the mock. */
        pump(p, 100);
        check(portal_ready(p), "ready after start");
        check(!portal_revoked(p), "not revoked after start");
        int motion_before = log_count("NotifyPointerMotionAbsolute ");
        int buttons_before = log_count("NotifyPointerButton ");
        int axis_before = log_count("NotifyPointerAxis ");
        gint64 t0 = g_get_monotonic_time();
        check(portal_move(p, 100, 50), "move");
        check(portal_button(p, MOUSE_LEFT, true, 100, 50), "button down");
        check(portal_button(p, MOUSE_LEFT, false, 100, 50), "button up");
        check(portal_click(p, MOUSE_RIGHT, 100, 50), "right click");
        check(portal_click(p, MOUSE_MIDDLE, 100, 50), "middle click");
        check(portal_dclick(p, 100, 50), "double click");
        check(portal_scroll(p, 0, -1), "scroll");
        check(portal_drag(p, 100, 50, 200, 60), "drag");
        check(!portal_move(p, -1, 50) && !portal_move(p, 1280, 50), "out of bounds refused");
        /* Settle delays (~200 ms here) run on timers, not inside the calls. */
        check(g_get_monotonic_time() - t0 < 10000, "input calls return without waiting");
        pump(p, 600);
        int motion = log_count("NotifyPointerMotionAbsolute ") - motion_before;
        int buttons = log_count("NotifyPointerButton ") - buttons_before;
        int axis = log_count("NotifyPointerAxis ") - axis_before;
        /* One positioning per action; buttons at the same point do not resend it. */
        check(motion == 6, "mock logged pointer motion (move + 2 clicks + 1 dclick + 2 drag)");
        check(buttons == 12, "mock logged pointer buttons (1 down + 1 up + 2x2 click + 2x2 dclick + 2 drag)");
        check(axis >= 1, "mock logged pointer axis");
        printf("counts motion=%d buttons=%d axis=%d\n", motion, buttons, axis);
        check(log_count(scaled ? " 200 100" : " 100 50") >= 1, "motion mapped to stream pixels");
        /* The Wayland loop polls GLib's fds and wakes for the next step. */
        int buttons_mid = log_count("NotifyPointerButton ");
        check(portal_click(p, MOUSE_LEFT, 100, 50), "click queued");
        struct pollfd pf[PORTAL_POLL_MAX];
        int wait = 100;
        int n = portal_poll_prepare(p, pf, &wait);
        check(n >= 1 && wait >= 0 && wait <= 20, "GLib fds and step timer reach the poll");
        portal_poll_check(p, poll(pf, (nfds_t)n, wait) < 0 ? NULL : pf);
        for (int i = 0; i < 20; i++) {
            wait = 100;
            n = portal_poll_prepare(p, pf, &wait);
            portal_poll_check(p, poll(pf, (nfds_t)n, wait) < 0 ? NULL : pf);
        }
        pump(p, 100);
        check(log_count("NotifyPointerButton ") - buttons_mid == 2, "poll-driven click delivered");
        if (kde) {
            check(portal_move(p, 1000, 700), "KWin move in logical stream");
            pump(p, 200);
            check(log_count(" 1000 700") >= 1, "KWin: logical coords, no clamp");
        } else if (hidpi) {
            /* Logical stream size: beyond it, clamp absolute and move the rest relative. */
            check(portal_move(p, 1000, 700), "move beyond logical stream size");
            pump(p, 200);
            check(log_count(" 1279 799") >= 1 && log_count(" 360.5 300.5") >= 1,
                  "absolute clamped, remainder relative");
            /* A glide: far more moves than the queue holds, the last one wins. */
            bool all = true;
            int before = log_count("NotifyPointerMotionAbsolute ");
            for (int i = 0; i < 200; i++) all = portal_move(p, 1000 + i, 700) && all;
            check(all, "no move of a glide is refused");
            pump(p, 200);
            check(log_count("NotifyPointerMotionAbsolute ") - before <= 3, "stale moves are not sent");
            check(log_count(" 559.5 300.5") == 1, "the last move arrives"); /* (1199 * 2 - 1279) / 2 */
        }
        if (strcmp(mode, "success") == 0) {
            /* A second monitor ends the session; once it is gone a new one starts. */
            Output second = { .x = 1280, .w = 1280, .h = 800, .configured = true };
            g_test_output.next = &second;
            pump(p, 50);
            check(!portal_ready(p) && !portal_start(p), "two outputs refused");
            pump(p, 50);
            check(log_count("Session.Close ") == 1, "the refused session stops sharing");
            g_test_output.next = NULL;
            check(!portal_ready(p), "the old session stays closed");
            check(portal_start(p) && portal_ready(p), "a new session starts");
            pump(p, 100);
            check(portal_ready(p) && portal_move(p, 100, 50), "input works again");
        }
        if (strcmp(mode, "revoke") == 0) {
            check(trigger_revoke(), "revoke trigger sent");
            check(pump_for_revoked(p, 2000), "revocation observed");
            check(!portal_ready(p), "not ready after revocation");
            check(portal_move(p, 100, 50) == false, "input refused after revocation");
            check(portal_start(p) && portal_ready(p), "a new session starts after revocation");
        }
    } else {
        check(!portal_ready(p), "not ready after deny");
        check(!portal_move(p, 100, 50), "input refused after deny");
    }
    portal_destroy(p);
    printf("%s mode=%s\n", failures ? "FAILED" : "OK", mode);
    return failures ? 1 : 0;
}
