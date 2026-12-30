#define _POSIX_C_SOURCE 200809L

/* Optional input adapter over org.freedesktop.portal.RemoteDesktop via
   libportal + GIO. No D-Bus wire framing here.

   Flow: create a RemoteDesktop session asking for the pointer and one monitor
   stream; the CreateRemoteDesktopSession result arrives via callback, then
   Start (external user consent, may take arbitrarily long) via callback.

   Layout: stream mapping ids are not implemented, so a session is accepted
   only when the compositor has exactly one configured wl_output at 0,0 with a
   positive logical size matching the single positive-sized stream, and the
   session device set is pointer-only. Input coordinates are composite output
   pixels; the output sits at 0,0 so they equal stream-local logical pixels.
   Anything else fails closed before any input is sent, and a layout change
   while ready clears the accepted state.

   Lifetime: the struct is refcounted. The owner holds one reference; every
   outstanding async call (create, start) and the pending consent timeout
   holds another, released in its callback on every path. Destroy marks the
   Portal closing, cancels, closes the session explicitly and drops the owner
   reference; callbacks that finish after that discard their result and never
   start a session.

   Liveness: the portal emits "closed" when the user revokes the session;
   portal_revoked() tells the caller to tear the overlay down and stop input.

   No persistence is requested (restore_token NULL), so every start is a fresh
   consent. Video frames are never read or processed. */

#include "curuk.h"
#include "log.h"
#include "wayland_internal.h"

#include <gio/gio.h>
#include <libportal/portal.h>
#include <linux/input-event-codes.h>

#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

/* GNOME 50 consent needs a toggle plus Share; 10 s expired before a reply. */
#define PORTAL_CONSENT_TIMEOUT_MS 60000
/* Largest action (double click, drag) is 6 steps; room for a few queued ones. */
#define PORTAL_STEPS 32

/* One portal request, sent delay_ms after the previous step ran. */
typedef enum { STEP_ABS, STEP_REL, STEP_BUTTON, STEP_AXIS, STEP_AXIS_STOP } StepKind;
typedef struct {
    StepKind kind;
    unsigned delay_ms;
    double a, b;
    int code;
    bool pressed;
} Step;

struct Portal {
    int refs;
    XdpPortal *portal;
    XdpSession *session;
    GCancellable *cancellable;
    GMainLoop *loop;
    gulong closed_id;
    bool creating;
    bool starting;
    bool ready;
    bool revoked;
    bool failed;
    bool cancelled;
    bool closing;
    int32_t out_x;
    int32_t out_y;
    int32_t out_w;
    int32_t out_h;
    int32_t px_w; /* output in device pixels (wl_output mode), 0 if unknown */
    int32_t px_h;
    uint32_t stream_id;
    int32_t stream_w;
    int32_t stream_h;
    double last_sx, last_sy; /* last pointer_to target, stream pixels */
    bool have_last;
    bool last_split; /* last pointer_to needed the relative remainder */
    Step steps[PORTAL_STEPS]; /* ring: head is next to run */
    unsigned head, count;
    unsigned tail_move; /* steps at the tail that are one plain move, else 0 */
    guint timer; /* armed for the head step's delay; holds a Portal ref */
    GPollFD pfds[PORTAL_POLL_MAX];
    int npfds;
    gint prio;
    bool acquired; /* default context owned between poll prepare and check */
};

static void
portal_ref(Portal *p)
{
    p->refs++;
}

static void
portal_unref(Portal *p)
{
    if (!p || --p->refs > 0) return;
    if (p->loop) g_main_loop_unref(p->loop);
    if (p->cancellable) g_object_unref(p->cancellable);
    if (p->portal) g_object_unref(p->portal);
    g_free(p);
}

static void
portal_quit_loop(Portal *p)
{
    if (p->loop && g_main_loop_is_running(p->loop))
        g_main_loop_quit(p->loop);
}

static void
portal_drop_stream(Portal *p)
{
    p->ready = false;
    p->stream_id = 0;
    p->stream_w = 0;
    p->have_last = false;
    p->last_split = false;
    p->stream_h = 0;
    p->count = 0; /* pending steps target a stream that no longer exists */
}

static void
portal_fail(Portal *p)
{
    p->failed = true;
    portal_drop_stream(p);
    portal_quit_loop(p);
}

/* Snapshot the compositor layout. Accepted only when there is exactly one
   configured output, it sits at (0,0), and its logical size is positive. */
static bool
portal_take_layout(Portal *p)
{
    Output *only = NULL;
    for (Output *o = g_outputs; o; o = o->next) {
        if (!o->configured) continue;
        if (only) {
            LOG_WARN("portal: multiple wl_outputs; stream mapping is not implemented, refusing");
            return false;
        }
        only = o;
    }
    if (!only) {
        LOG_WARN("portal: no configured wl_output; refusing");
        return false;
    }
    if (only->x != 0 || only->y != 0 || only->w <= 0 || only->h <= 0) {
        LOG_WARN("portal: output at %d,%d size %dx%d is not a positive single display at 0,0; refusing",
                 only->x, only->y, only->w, only->h);
        return false;
    }
    p->out_x = only->x;
    p->out_y = only->y;
    p->out_w = only->w;
    p->out_h = only->h;
    /* Both report a logical stream size, but Mutter divides absolute coords by
       the scale while xdp-kde passes them to KWin as logical (layer-shell = KWin). */
    bool rotated = only->transform % 2 != 0;
    p->px_w = g_layer_shell ? 0 : rotated ? only->mode_h : only->mode_w;
    p->px_h = g_layer_shell ? 0 : rotated ? only->mode_w : only->mode_h;
    return true;
}

static bool
portal_layout_matches(const Portal *p)
{
    Output *only = NULL;
    for (Output *o = g_outputs; o; o = o->next) {
        if (!o->configured) continue;
        if (only) return false;
        only = o;
    }
    return only && only->x == p->out_x && only->y == p->out_y &&
        only->w == p->out_w && only->h == p->out_h;
}

static void
portal_release_session(Portal *p)
{
    if (!p->session) return;
    if (p->closed_id) {
        g_signal_handler_disconnect(p->session, p->closed_id);
        p->closed_id = 0;
    }
    xdp_session_close(p->session);
    g_object_unref(p->session);
    p->session = NULL;
}

static void
portal_on_closed(XdpSession *session, gpointer data)
{
    (void)session;
    Portal *p = data;
    if (!p) return;
    if (p->ready && !p->closing) LOG_INFO("portal: session closed by the user or compositor");
    p->revoked = true;
    portal_drop_stream(p);
    portal_quit_loop(p);
}

/* Parse the single stream the portal returned. Streams is an array of
   (u id, a{sv} props). One positive-sized stream whose size matches the
   single logical output at 0,0 is accepted; a mismatched or ambiguous layout
   fails closed rather than guess the coordinate space. Stream mapping ids
   are not implemented: the stream position property is ignored and never
   compensated for. */
static bool
portal_take_stream(Portal *p, GVariant *streams)
{
    if (!streams || g_variant_n_children(streams) != 1) {
        LOG_WARN("portal: expected one monitor stream, got %u",
                 streams ? (unsigned)g_variant_n_children(streams) : 0u);
        return false;
    }
    GVariant *child = g_variant_get_child_value(streams, 0);
    if (!child) return false;
    guint32 id = 0;
    GVariant *props = NULL;
    g_variant_get(child, "(u@a{sv})", &id, &props);
    bool ok = false;
    if (id != 0 && props) {
        GVariant *size = g_variant_lookup_value(props, "size", G_VARIANT_TYPE("(ii)"));
        if (size) {
            gint32 sw = 0, sh = 0;
            g_variant_get(size, "(ii)", &sw, &sh);
            if (sw > 0 && sh > 0) {
                /* Mutter 50 and KDE 6.6 report logical stream sizes on scaled
                   displays; only the aspect must match (1 px rounding allowed). */
                long long cross = (long long)sw * p->out_h - (long long)sh * p->out_w;
                long long slack = (long long)(sw > sh ? sw : sh) + (p->out_w > p->out_h ? p->out_w : p->out_h);
                if (cross > slack || -cross > slack) {
                    LOG_WARN("portal: stream %dx%d does not match output %dx%d at %d,%d; refusing layout",
                             sw, sh, p->out_w, p->out_h, p->out_x, p->out_y);
                } else {
                    p->stream_id = id;
                    p->stream_w = sw;
                    p->stream_h = sh;
                    ok = true;
                    LOG_INFO("portal: stream %dx%d for output %dx%d (%dx%d px)",
                             sw, sh, p->out_w, p->out_h, p->px_w, p->px_h);
                }
            } else {
                LOG_WARN("portal: stream has nonpositive size %dx%d", sw, sh);
            }
            g_variant_unref(size);
        } else {
            LOG_WARN("portal: stream %u has no size property", (unsigned)id);
        }
        g_variant_unref(props);
    } else {
        LOG_WARN("portal: stream entry has no id or properties");
    }
    g_variant_unref(child);
    return ok;
}

static void
session_start_reply(GObject *source, GAsyncResult *res, gpointer data)
{
    Portal *p = data;
    p->starting = false;
    GError *err = NULL;
    if (!xdp_session_start_finish(XDP_SESSION(source), res, &err)) {
        bool cancelled = g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED);
        if (!p->closing) {
            if (cancelled) {
                /* GNOME 50 Cancel arrives here; without this the only line
                   printed blames a missing portal. */
                if (!p->failed) LOG_WARN("portal: consent denied or cancelled");
                p->cancelled = true;
            } else
                LOG_WARN("portal: start rejected: %s", err ? err->message : "unknown");
        }
        g_clear_error(&err);
        portal_fail(p);
        portal_unref(p);
        return;
    }
    if (p->closing || p->revoked || !p->session) {
        portal_fail(p);
        portal_unref(p);
        return;
    }

    /* Devices are a bitmask; pointer-only was requested. Any other granted
       device means the session does not match that request. */
    XdpDeviceType devices = xdp_session_get_devices(p->session);
    if (devices != XDP_DEVICE_POINTER) {
        LOG_WARN("portal: session devices 0x%x are not pointer-only", (unsigned)devices);
        portal_fail(p);
        portal_unref(p);
        return;
    }

    GVariant *streams = xdp_session_get_streams(p->session);
    bool ok = portal_take_layout(p) && portal_take_stream(p, streams);
    if (streams) g_variant_unref(streams);
    if (!ok) {
        portal_fail(p);
        portal_unref(p);
        return;
    }
    p->ready = true;
    portal_quit_loop(p);
    portal_unref(p);
}

static gboolean
portal_timeout(gpointer data)
{
    Portal *p = data;
    if (!p->failed && !p->closing)
        LOG_WARN("portal: no consent reply within %d s", PORTAL_CONSENT_TIMEOUT_MS / 1000);
    p->failed = true;
    portal_drop_stream(p);
    portal_quit_loop(p);
    return G_SOURCE_CONTINUE;
}

static void
portal_timeout_detach(gpointer data)
{
    /* The source's own reference on the Portal dies with the source. */
    portal_unref(data);
}

static void
session_create_reply(GObject *source, GAsyncResult *res, gpointer data)
{
    Portal *p = data;
    p->creating = false;
    GError *err = NULL;
    XdpSession *session = xdp_portal_create_remote_desktop_session_finish(
        XDP_PORTAL(source), res, &err);
    if (!session) {
        bool cancelled = g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED);
        if (!p->closing) {
            if (cancelled)
                p->cancelled = true;
            else
                LOG_WARN("portal: create session failed: %s", err ? err->message : "unknown");
        }
        g_clear_error(&err);
        portal_fail(p);
        portal_unref(p);
        return;
    }
    if (p->closing) {
        /* Destroy already raced ahead of this completion: close the late
           session, never start it. */
        xdp_session_close(session);
        g_object_unref(session);
        portal_drop_stream(p);
        portal_unref(p);
        return;
    }
    if (p->session) portal_release_session(p);
    p->session = session;
    p->closed_id = g_signal_connect(p->session, "closed",
                                    G_CALLBACK(portal_on_closed), p);
    p->starting = true;
    portal_ref(p);
    xdp_session_start(p->session, NULL, p->cancellable,
                      session_start_reply, p);
    portal_unref(p);
}

bool
portal_start(Portal *p)
{
    if (!p || !p->portal || p->closing) return false;
    portal_release_session(p); /* even if none can follow: it still shares the screen */
    if (!portal_take_layout(p)) {
        portal_fail(p);
        return false;
    }
    p->ready = false;
    p->revoked = false;
    p->failed = false;
    p->cancelled = false;
    portal_drop_stream(p);

    if (p->cancellable) g_object_unref(p->cancellable);
    p->cancellable = g_cancellable_new();
    if (!p->cancellable) return false;
    if (p->loop) g_main_loop_unref(p->loop);
    p->loop = g_main_loop_new(NULL, FALSE);
    if (!p->loop) return false;

    p->creating = true;
    portal_ref(p);
    xdp_portal_create_remote_desktop_session_full(
        p->portal,
        XDP_DEVICE_POINTER,
        XDP_OUTPUT_MONITOR,
        XDP_REMOTE_DESKTOP_FLAG_NONE,
        XDP_CURSOR_MODE_HIDDEN,
        XDP_PERSIST_MODE_NONE,
        NULL,
        p->cancellable,
        session_create_reply,
        p);

    GSource *timeout = g_timeout_source_new(PORTAL_CONSENT_TIMEOUT_MS);
    if (timeout) {
        portal_ref(p);
        g_source_set_callback(timeout, portal_timeout, p, portal_timeout_detach);
        g_source_attach(timeout, NULL);
    }
    g_main_loop_run(p->loop);
    if (timeout) {
        /* portal_timeout returns G_SOURCE_CONTINUE, so detach runs on destroy
           and releases the source's Portal ref. */
        g_source_destroy(timeout);
        g_source_unref(timeout);
    }

    if (p->cancelled || p->failed || p->revoked || !p->ready) {
        portal_drop_stream(p);
        if (p->cancellable) g_cancellable_cancel(p->cancellable);
        portal_release_session(p);
        return false;
    }
    return true;
}

bool
portal_ready(const Portal *p)
{
    if (!p || !p->ready || p->revoked || p->failed || p->closing) return false;
    if (!p->session || p->stream_id == 0 || p->stream_w <= 0 || p->stream_h <= 0)
        return false;
    return portal_layout_matches(p);
}

bool
portal_busy(const Portal *p)
{
    return p && p->count;
}

bool
portal_revoked(const Portal *p)
{
    return p && (p->revoked || p->closing);
}

void
portal_dispatch(Portal *p)
{
    if (!p || p->closing) return;
    GMainContext *ctx = g_main_context_default();
    while (g_main_context_iteration(ctx, FALSE)) {}
    /* A layout change under a ready session invalidates the mapping; clear
       the accepted state so the caller tears the overlay down. */
    if (p->ready && !p->revoked && !p->failed && !portal_layout_matches(p)) {
        LOG_WARN("portal: output layout changed; dropping accepted session");
        portal_fail(p);
    }
}

/* Map logical output pixels to stream pixels (scaled by stream/output). Only a session
   whose single output sits at 0,0 and matches the stream is accepted;
   anything else is refused before any request is sent. */
static bool
stream_point(const Portal *p, double x, double y, double *sx, double *sy)
{
    if (!portal_ready(p)) return false;
    if (p->out_x != 0 || p->out_y != 0) return false;
    if (!(x >= (double)p->out_x && y >= (double)p->out_y &&
          x < (double)p->out_x + p->out_w && y < (double)p->out_y + p->out_h))
        return false;
    double lx = x - (double)p->out_x;
    double ly = y - (double)p->out_y;
    /* Absolute motion is in the stream's pixel space, which is device pixels:
       KDE reports that as the stream size, Mutter reports the logical size
       but divides coordinates by the monitor scale (GNOME 50, verified). */
    double pw = p->px_w > 0 ? p->px_w : p->stream_w;
    double ph = p->px_h > 0 ? p->px_h : p->stream_h;
    lx *= pw / (double)p->out_w;
    ly *= ph / (double)p->out_h;
    if (!(lx < pw && ly < ph))
        return false;
    *sx = lx;
    *sy = ly;
    return true;
}

/* Waits between steps run on a GLib timeout instead of sleeping, so the
   Wayland loop keeps drawing and reading keys while a click settles. */
static void steps_kick(Portal *p);

static void
step_run(Portal *p, const Step *st)
{
    switch (st->kind) {
    case STEP_ABS: xdp_session_pointer_position(p->session, p->stream_id, st->a, st->b); break;
    case STEP_REL: xdp_session_pointer_motion(p->session, st->a, st->b); break;
    case STEP_BUTTON: xdp_session_pointer_button(p->session, st->code, st->pressed); break;
    case STEP_AXIS: xdp_session_pointer_axis(p->session, FALSE, st->a, st->b); break;
    case STEP_AXIS_STOP: xdp_session_pointer_axis(p->session, TRUE, 0.0, 0.0); break;
    }
}

static gboolean
steps_due(gpointer data)
{
    Portal *p = data;
    p->timer = 0;
    if (p->count && !p->closing) {
        p->steps[p->head].delay_ms = 0;
        steps_kick(p);
    }
    return G_SOURCE_REMOVE;
}

static void
steps_kick(Portal *p)
{
    while (p->count && !p->timer) {
        if (!portal_ready(p)) { p->count = 0; return; }
        Step *st = &p->steps[p->head];
        if (st->delay_ms) {
            portal_ref(p);
            p->timer = g_timeout_add_full(G_PRIORITY_HIGH, st->delay_ms, steps_due, p,
                                          portal_timeout_detach);
            return;
        }
        Step now = *st;
        p->head = (p->head + 1) % PORTAL_STEPS;
        p->count--;
        step_run(p, &now);
    }
}

static bool
steps_room(Portal *p, unsigned n)
{
    if (p->count + n <= PORTAL_STEPS) return true;
    LOG_WARN("portal: %u input steps still pending; dropping action", p->count);
    return false;
}

static void
step_push(Portal *p, Step st)
{
    p->steps[(p->head + p->count) % PORTAL_STEPS] = st;
    p->count++;
    p->tail_move = 0;
}

/* xdg-desktop-portal 1.21 drops absolute motion outside the reported stream
   size, which Mutter gives in logical pixels while dividing coordinates by the
   scale (GNOME 50 at 150 %: only the top-left 2/3 was reachable). Clamp the
   absolute part into the stream and send the rest as logical relative motion.
   At most 2 steps. */
static void
pointer_to(Portal *p, unsigned delay_ms, double sx, double sy)
{
    double ax = sx < p->stream_w - 1 ? sx : p->stream_w - 1;
    double ay = sy < p->stream_h - 1 ? sy : p->stream_h - 1;
    p->last_sx = sx;
    p->last_sy = sy;
    p->have_last = true;
    p->last_split = ax != sx || ay != sy;
    step_push(p, (Step){ .kind = STEP_ABS, .delay_ms = delay_ms, .a = ax, .b = ay });
    if (!p->last_split) return;
    double kx = p->px_w > 0 ? (double)p->px_w / p->out_w : 1.0;
    double ky = p->px_h > 0 ? (double)p->px_h / p->out_h : 1.0;
    /* Same-frame absolute + relative lost the relative part 1 of 16 times. */
    step_push(p, (Step){ .kind = STEP_REL, .delay_ms = 20, .a = (sx - ax) / kx, .b = (sy - ay) / ky });
}

/* GNOME 50 orders motion and buttons by frame: without one 60 Hz frame
   between them a press landed at the previous point (1 of 17). ~20 ms is
   under a tenth of one keystroke. Mutter applies relative motion later than
   absolute: after a split move 20 ms lost 2 of 16 races, so wait 60 ms. */
static unsigned
settle_ms(const Portal *p)
{
    return p->last_split ? 60 : 20;
}

/* Re-sending the split motion right before the button let Mutter apply the
   button before the relative part (GNOME 50: release 300 px off). At most 3 steps. */
static void
button_at(Portal *p, unsigned delay_ms, MouseBtn btn, bool pressed, double sx, double sy)
{
    if (!p->have_last || p->last_sx != sx || p->last_sy != sy) {
        pointer_to(p, delay_ms, sx, sy);
        delay_ms = 0;
    }
    int code = btn == MOUSE_RIGHT ? BTN_RIGHT : btn == MOUSE_MIDDLE ? BTN_MIDDLE : BTN_LEFT;
    step_push(p, (Step){ .kind = STEP_BUTTON, .delay_ms = delay_ms, .code = code, .pressed = pressed });
}

bool
portal_move(Portal *p, double x, double y)
{
    double sx, sy;
    if (!stream_point(p, x, y, &sx, &sy)) return false;
    /* Frames of a glide come faster than split moves can be sent: a move that
       has not started gives way to the newer one. */
    if (p->tail_move && p->count > p->tail_move) p->count -= p->tail_move;
    if (!steps_room(p, 2)) return false;
    unsigned before = p->count;
    pointer_to(p, 0, sx, sy);
    p->tail_move = p->count - before;
    steps_kick(p);
    return true;
}

bool
portal_button(Portal *p, MouseBtn btn, bool pressed, double x, double y)
{
    double sx, sy;
    if (!stream_point(p, x, y, &sx, &sy) || !steps_room(p, 3)) return false;
    button_at(p, 0, btn, pressed, sx, sy);
    steps_kick(p);
    return true;
}

/* A release in the same frame as its press sat in Mutter until the next input
   event (GNOME 50, 150 %: 6 of 20 clicks), so press and release settle too. */
static void
click_steps(Portal *p, MouseBtn btn, double sx, double sy)
{
    pointer_to(p, 0, sx, sy);
    button_at(p, settle_ms(p), btn, true, sx, sy);
    button_at(p, settle_ms(p), btn, false, sx, sy);
}

bool
portal_click(Portal *p, MouseBtn btn, double x, double y)
{
    double sx, sy;
    if (!stream_point(p, x, y, &sx, &sy) || !steps_room(p, 4)) return false;
    click_steps(p, btn, sx, sy);
    steps_kick(p);
    return true;
}

bool
portal_dclick(Portal *p, double x, double y)
{
    double sx, sy;
    if (!stream_point(p, x, y, &sx, &sy) || !steps_room(p, 6)) return false;
    /* Position once: a second split move raced its press (GNOME 50). */
    click_steps(p, MOUSE_LEFT, sx, sy);
    button_at(p, settle_ms(p), MOUSE_LEFT, true, sx, sy);
    button_at(p, settle_ms(p), MOUSE_LEFT, false, sx, sy);
    steps_kick(p);
    return true;
}

bool
portal_scroll(Portal *p, double dx, double dy)
{
    if (!portal_ready(p) || !steps_room(p, 3)) return false;
    if (dy != 0.0) step_push(p, (Step){ .kind = STEP_AXIS, .b = dy });
    if (dx != 0.0) step_push(p, (Step){ .kind = STEP_AXIS, .a = dx });
    if (dx != 0.0 || dy != 0.0) step_push(p, (Step){ .kind = STEP_AXIS_STOP });
    steps_kick(p);
    return true;
}

/* Both points are checked before anything is queued, so a press is always
   followed by its release. */
bool
portal_drag(Portal *p, double x0, double y0, double x1, double y1)
{
    double sx0, sy0, sx1, sy1;
    if (!stream_point(p, x0, y0, &sx0, &sy0) || !stream_point(p, x1, y1, &sx1, &sy1) ||
        !steps_room(p, 6))
        return false;
    pointer_to(p, 0, sx0, sy0);
    button_at(p, settle_ms(p), MOUSE_LEFT, true, sx0, sy0);
    pointer_to(p, 0, sx1, sy1);
    button_at(p, settle_ms(p), MOUSE_LEFT, false, sx1, sy1);
    steps_kick(p);
    return true;
}

/* GLib's default context (D-Bus replies, Session.Closed, step timers) shares
   the Wayland poll: prepare/query before it, check/dispatch after it. */
int
portal_poll_prepare(Portal *p, struct pollfd *fds, int *timeout_ms)
{
    if (!p || p->acquired) return 0;
    GMainContext *ctx = g_main_context_default();
    if (!g_main_context_acquire(ctx)) return 0;
    p->acquired = true;
    g_main_context_prepare(ctx, &p->prio);
    gint wait = -1;
    int n = g_main_context_query(ctx, p->prio, &wait, p->pfds, PORTAL_POLL_MAX);
    if (n > PORTAL_POLL_MAX) {
        /* Unpolled sources still progress, one short timeout at a time. */
        n = PORTAL_POLL_MAX;
        if (wait < 0 || wait > 10) wait = 10;
    }
    p->npfds = n;
    for (int i = 0; i < n; i++)
        fds[i] = (struct pollfd){ .fd = p->pfds[i].fd, .events = (short)p->pfds[i].events };
    if (wait >= 0 && (*timeout_ms < 0 || wait < *timeout_ms)) *timeout_ms = wait;
    return n;
}

void
portal_poll_check(Portal *p, const struct pollfd *fds)
{
    if (!p || !p->acquired) return;
    GMainContext *ctx = g_main_context_default();
    for (int i = 0; i < p->npfds; i++)
        p->pfds[i].revents = fds ? (gushort)fds[i].revents : 0;
    if (g_main_context_check(ctx, p->prio, p->pfds, p->npfds))
        g_main_context_dispatch(ctx);
    p->acquired = false;
    g_main_context_release(ctx);
}

Portal *
portal_create(void)
{
    Portal *p = g_new0(Portal, 1);
    if (!p) return NULL;
    p->refs = 1;
    p->portal = xdp_portal_new();
    p->cancellable = g_cancellable_new();
    if (!p->portal || !p->cancellable) {
        portal_destroy(p);
        return NULL;
    }
    return p;
}

void
portal_destroy(Portal *p)
{
    if (!p) return;
    /* Closing is permanent: queued callbacks discard their result and only
       release their reference. The owner reference drops last; if an async
       call or the timeout still holds a reference, the struct outlives this
       call and is freed by the last release. */
    p->closing = true;
    p->ready = false;
    p->count = 0;
    if (p->timer) {
        g_source_remove(p->timer); /* destroy notify drops the timer's ref */
        p->timer = 0;
    }
    portal_quit_loop(p);
    if (p->cancellable) g_cancellable_cancel(p->cancellable);
    portal_release_session(p);
    portal_unref(p);
}
