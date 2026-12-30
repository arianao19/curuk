#define _POSIX_C_SOURCE 200809L

#include "curuk.h"
#include "config.h"
#include "ipc.h"
#include "log.h"
#include "panel.h"
#include "platform_draw.h"
#include "../platform.h"
#include "../shell_xdg.h"
#include "wayland_internal.h"
#include "../label_font.h"
#include "../xkb_names.h"

#include <errno.h>
#include <cairo/cairo.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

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
struct zxdg_output_manager_v1 *g_xdg_output_mgr;
struct wp_viewporter *g_viewporter;
struct wp_fractional_scale_manager_v1 *g_frac_mgr;
struct xkb_context *g_xkb_ctx;
struct xkb_keymap *g_xkb_keymap;
struct xkb_state *g_xkb_state;
Output *g_outputs;
Output *g_active_output;
Overlay g_overlay;
bool g_running = true;
Point g_cursor = { 0, 0 };

Portal *g_portal;
static cairo_t *draw_cr;
static Output *pointer_output;
static bool panel_active;
static bool reshow;        /* portal click-and-stay: overlay returns after the click */
static uint32_t reshow_at;
#define RESHOW_SETTLE_MS 60 /* the clicked window takes focus first */
/* Registry truth for diagnostics: set from actual wl_registry.global events.
   g_* may also be bound by an earlier attempt in CURUK_BACKEND=wayland mode,
   so presence is judged from these flags only. */
static bool seen_registry;
static bool seen_compositor, seen_shm, seen_seat, seen_output;
static bool seen_layer_shell, seen_vpm, seen_xdg_wm_base;

static uint32_t
now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static Output *first_output(void) { return g_outputs; }

static Output *pick_output(void)
{
    for (Output *o = g_outputs; o; o = o->next)
        if (g_cursor.x >= o->x && g_cursor.x < o->x + o->w &&
            g_cursor.y >= o->y && g_cursor.y < o->y + o->h)
            return o;
    return g_active_output ? g_active_output : first_output();
}

static void overlay_redraw_internal(void);

static void
set_argb(cairo_t *cr, uint32_t argb)
{
    cairo_set_source_rgba(cr,
        ((argb >> 16) & 0xFF) / 255.0, ((argb >> 8) & 0xFF) / 255.0,
        (argb & 0xFF) / 255.0, ((argb >> 24) & 0xFF) / 255.0);
}

static void wl_fill(Rect r, uint32_t argb)
{
    if (!draw_cr) return;
    set_argb(draw_cr, argb);
    cairo_rectangle(draw_cr, r.x - g_overlay.ox, r.y - g_overlay.oy, r.w, r.h);
    cairo_fill(draw_cr);
}

static void wl_rect(Rect r, uint32_t argb, double line)
{
    if (!draw_cr) return;
    set_argb(draw_cr, argb);
    cairo_set_line_width(draw_cr, line);
    cairo_rectangle(draw_cr, r.x - g_overlay.ox, r.y - g_overlay.oy, r.w, r.h);
    cairo_stroke(draw_cr);
}

static void wl_text(double x, double y, const char *text, uint32_t argb, double size)
{
    if (!draw_cr) return;
    set_argb(draw_cr, argb);
    cairo_select_font_face(draw_cr, "Monospace", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(draw_cr, size);
    cairo_move_to(draw_cr, x - g_overlay.ox, y - g_overlay.oy);
    cairo_show_text(draw_cr, text);
}

static void output_update_size(Output *o)
{
    if (o->logical) {
        o->x = o->lx; o->y = o->ly; o->w = o->lw; o->h = o->lh;
        return;
    }
    int scale = o->scale > 0 ? o->scale : 1;
    bool rotated = o->transform % 2 != 0;
    o->w = (rotated ? o->mode_h : o->mode_w) / scale;
    o->h = (rotated ? o->mode_w : o->mode_h) / scale;
}

static void output_geometry(void *data, struct wl_output *wo, int32_t x, int32_t y,
    int32_t pw, int32_t ph, int32_t subpixel, const char *make, const char *model, int32_t transform)
{
    Output *o = data;
    (void)wo; (void)pw; (void)ph; (void)subpixel; (void)make; (void)model;
    o->transform = transform;
    o->x = x; o->y = y;
    output_update_size(o);
}

static void output_mode(void *data, struct wl_output *wo, uint32_t flags,
    int32_t w, int32_t h, int32_t refresh)
{
    Output *o = data;
    (void)wo;
    if ((flags & WL_OUTPUT_MODE_CURRENT) || !o->configured) {
        o->mode_w = w; o->mode_h = h;
        o->refresh = refresh;
        output_update_size(o);
        o->configured = true;
    }
}

static void output_done(void *data, struct wl_output *wo) { (void)data; (void)wo; }
static void output_scale(void *data, struct wl_output *wo, int32_t factor)
{
    Output *o = data;
    (void)wo;
    o->scale = factor;
    output_update_size(o);
}

static const struct wl_output_listener output_listener = {
    .geometry = output_geometry, .mode = output_mode, .done = output_done, .scale = output_scale,
};

static void xdg_output_pos(void *data, struct zxdg_output_v1 *x, int32_t px, int32_t py)
{
    Output *o = data;
    (void)x;
    o->lx = px; o->ly = py;
}

static void xdg_output_size(void *data, struct zxdg_output_v1 *x, int32_t w, int32_t h)
{
    Output *o = data;
    (void)x;
    if (w <= 0 || h <= 0) return;
    o->lw = w; o->lh = h;
    o->logical = true;
    output_update_size(o);
}

static void xdg_output_done(void *data, struct zxdg_output_v1 *x)
{
    (void)x;
    output_update_size(data);
}

static void xdg_output_name(void *data, struct zxdg_output_v1 *x, const char *s)
{ (void)data; (void)x; (void)s; }

static const struct zxdg_output_v1_listener xdg_output_listener = {
    .logical_position = xdg_output_pos, .logical_size = xdg_output_size,
    .done = xdg_output_done, .name = xdg_output_name, .description = xdg_output_name,
};

static void output_bind_xdg(Output *o)
{
    if (!g_xdg_output_mgr || o->xdg || !o->wl) return;
    o->xdg = zxdg_output_manager_v1_get_xdg_output(g_xdg_output_mgr, o->wl);
    if (o->xdg) zxdg_output_v1_add_listener(o->xdg, &xdg_output_listener, o);
}

static void frac_preferred(void *data, struct wp_fractional_scale_v1 *f, uint32_t scale120)
{
    Overlay *ov = data;
    (void)f;
    if (ov != &g_overlay || scale120 == 0) return;
    double s = scale120 / 120.0;
    if (s == ov->scale) return;
    ov->scale = s;
    if (ov->visible) ov->redraw_pending = true;
}

static const struct wp_fractional_scale_v1_listener frac_listener = { .preferred_scale = frac_preferred };

/* Buffer at device resolution: fractional-scale + viewporter when offered,
   else the output's integer scale via wl_surface.set_buffer_scale. */
static void overlay_scale_init(Output *output)
{
    g_overlay.scale = output && output->scale > 0 ? output->scale : 1;
    if (g_viewporter)
        g_overlay.viewport = wp_viewporter_get_viewport(g_viewporter, g_overlay.surface);
    if (g_overlay.viewport && g_frac_mgr) {
        g_overlay.frac = wp_fractional_scale_manager_v1_get_fractional_scale(g_frac_mgr, g_overlay.surface);
        if (g_overlay.frac) wp_fractional_scale_v1_add_listener(g_overlay.frac, &frac_listener, &g_overlay);
    }
}

static void overlay_buffer_size(const Overlay *ov, int *bw, int *bh)
{
    double s = ov->scale > 0 ? ov->scale : 1;
    if (!ov->viewport)
        s = wl_surface_get_version(ov->surface) >= WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION ? (int)(s + 0.999) : 1;
    if (s > 8) s = 8;
    *bw = (int)(ov->width * s + 0.5);
    *bh = (int)(ov->height * s + 0.5);
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *surface,
    uint32_t serial, uint32_t width, uint32_t height)
{
    Overlay *ov = data;
    if (ov != &g_overlay) return;
    zwlr_layer_surface_v1_ack_configure(surface, serial);
    ov->configured = true;
    if (width > 0 && height > 0 && ((int)width != ov->width || (int)height != ov->height)) {
        ov->width = (int)width;
        ov->height = (int)height;
        if (ov->visible) ov->redraw_pending = true;
    }
    /* No buffer is attached before the first configure. Rendering is driven
       by the caller's frame (core draw) or a coalesced retry; a pending retry
       is left for the core loop, never drawn or cleared here. */
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *surface)
{
    Overlay *ov = data;
    (void)surface;
    if (ov != &g_overlay) return;
    panel_close();
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
    .configure = layer_configure, .closed = layer_closed,
};

/* xdg-shell role: a standard toplevel made fullscreen. This is the only
   overlay role GNOME/Mutter accepts; it is used with portal input, never to
   claim X11 or private compositor interfaces. configure is two requests deep:
   xdg_toplevel.configure carries states and the compositor's size, then
   xdg_surface.configure carries the serial that must be acked with a commit. */

static void xdg_surface_configure(void *data, struct xdg_surface *surface, uint32_t serial);

static void xdg_toplevel_configure(void *data, struct xdg_toplevel *toplevel,
    int32_t width, int32_t height, struct wl_array *states)
{
    Overlay *ov = data;
    (void)toplevel;
    if (ov != &g_overlay) return;
    bool fullscreen = false;
    if (states && states->size >= sizeof(uint32_t)) {
        const char *p = states->data;
        const char *end = p + states->size;
        for (; p + sizeof(uint32_t) <= end; p += sizeof(uint32_t)) {
            uint32_t st;
            memcpy(&st, p, sizeof st);
            /* Maximized is the requested state (see overlay_create_xdg). */
            if (st == XDG_TOPLEVEL_STATE_FULLSCREEN || st == XDG_TOPLEVEL_STATE_MAXIMIZED)
                fullscreen = true;
        }
    }
    ov->xdg_fullscreen = fullscreen;
    /* 0,0 means the client chooses; a fullscreen toplevel must still end up
       compositor-sized, so keep the previous known size and let the next
       configure update it. */
    if (width > 0 && height > 0) {
        ov->xdg_w = width;
        ov->xdg_h = height;
        ov->xdg_size_known = true;
    }
}

static void xdg_toplevel_close(void *data, struct xdg_toplevel *toplevel)
{
    Overlay *ov = data;
    (void)toplevel;
    if (ov != &g_overlay) return;
    panel_close();
}

static const struct xdg_toplevel_listener xdg_toplevel_listener = {
    .configure = xdg_toplevel_configure,
    .close = xdg_toplevel_close,
};

static void
xdg_surface_configure(void *data, struct xdg_surface *surface, uint32_t serial)
{
    Overlay *ov = data;
    (void)surface;
    if (ov != &g_overlay) return;
    xdg_surface_ack_configure(ov->xdg_surface, serial);
    /* The compositor has now accepted our fullscreen state. Only a
       fullscreen configure counts: before it the toplevel may be floating at
       the compositor's preferred size and must not host the grid. */
    if (!ov->xdg_fullscreen || !ov->xdg_size_known)
        return;
    ov->configured = true;
    if (ov->xdg_w != ov->width || ov->xdg_h != ov->height) {
        ov->width = ov->xdg_w;
        ov->height = ov->xdg_h;
        /* Clients cannot read their position. ASSUMPTION: panels sit top/left
           (GNOME default top bar), so the work area ends at the output's
           bottom-right corner. A bottom panel would shift aims by its height. */
        if (ov->output) {
            ov->ox = ov->output->x + ov->output->w - ov->width;
            ov->oy = ov->output->y + ov->output->h - ov->height;
        }
        /* Resize: drop buffers sized for the old geometry; the next acquire
           allocates at the compositor's chosen size. */
        for (int i = 0; i < OVERLAY_BUFFERS; i++)
            buffer_free(&ov->buffers[i]);
        ov->front = 0;
        if (ov->visible)
            overlay_redraw_internal();
    }
}

static const struct xdg_surface_listener xdg_surface_listener = {
    .configure = xdg_surface_configure,
};

static void
xdg_wm_base_ping(void *data, struct xdg_wm_base *wm_base, uint32_t serial)
{
    (void)data;
    xdg_wm_base_pong(wm_base, serial);
}

static const struct xdg_wm_base_listener xdg_wm_base_listener = {
    .ping = xdg_wm_base_ping,
};

static void kb_keymap(void *data, struct wl_keyboard *kb, uint32_t format, int fd, uint32_t size)
{
    (void)data; (void)kb;
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
    void *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return;
    if (g_xkb_keymap) xkb_keymap_unref(g_xkb_keymap);
    if (g_xkb_state) xkb_state_unref(g_xkb_state);
    g_xkb_state = NULL;
    g_xkb_keymap = xkb_keymap_new_from_string(g_xkb_ctx, map, XKB_KEYMAP_FORMAT_TEXT_V1, 0);
    munmap(map, size);
    if (g_xkb_keymap)
        g_xkb_state = xkb_state_new(g_xkb_keymap);
}

static void kb_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *keys)
{
    (void)d; (void)k; (void)s; (void)keys;
    /* May arrive while the overlay is still being created, before panel_active. */
    if (g_overlay.surface && sf == g_overlay.surface)
        g_overlay.keyboard_focus = true;
}
/* A click through the overlay takes keyboard focus away and gives it straight
   back; by the time the compositor answers a sync, it has settled. */
static void focus_settled(void *surface, struct wl_callback *cb, uint32_t serial)
{
    (void)serial;
    wl_callback_destroy(cb);
    if (panel_active && !reshow && surface == g_overlay.surface && !g_overlay.keyboard_focus)
        panel_close();
}
static const struct wl_callback_listener focus_listener = { .done = focus_settled };

static void kb_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf)
{
    (void)d; (void)k; (void)s;
    if (g_overlay.surface && sf == g_overlay.surface) {
        g_overlay.keyboard_focus = false;
        panel_key_up(0);
        /* Layer-shell surfaces are keyboard-interactive and lose focus by
           user action; xdg portal overlays are gated by the portal session,
           so focus loss closes them only once the session is gone. */
        if (g_overlay.role == WL_OVERLAY_LAYER) {
            struct wl_callback *cb = wl_display_sync(g_display);
            if (cb) wl_callback_add_listener(cb, &focus_listener, sf);
        } else if (panel_active && g_portal && portal_revoked(g_portal)) {
            panel_close();
        }
    }
}
static void kb_modifiers(void *d, struct wl_keyboard *k, uint32_t serial,
    uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group)
{
    (void)d; (void)k; (void)serial;
    if (!g_xkb_state) return;
    xkb_layout_index_t before = xkb_state_serialize_layout(g_xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    xkb_state_update_mask(g_xkb_state, depressed, latched, locked, 0, 0, group);
    /* The active layout is only known once the grid has the keyboard. */
    if (panel_active && before != xkb_state_serialize_layout(g_xkb_state, XKB_STATE_LAYOUT_EFFECTIVE)) {
        panel_load_labels();
        overlay_redraw_internal();
    }
}
static void kb_repeat(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay)
{ (void)d; (void)k; (void)rate; (void)delay; }

static int xkb_to_panel(xkb_keysym_t sym, xkb_keycode_t code)
{
    switch (sym) {
    case XKB_KEY_Escape: return 27;
    case XKB_KEY_Tab: case XKB_KEY_ISO_Left_Tab: return '\t';
    case XKB_KEY_Return: case XKB_KEY_KP_Enter: return '\r';
    case XKB_KEY_BackSpace: case XKB_KEY_Delete: return 127;
    case XKB_KEY_Up: return 0x81;
    case XKB_KEY_Down: return 0x82;
    case XKB_KEY_Left: return 0x83;
    case XKB_KEY_Right: return 0x84;
    case XKB_KEY_Page_Up: return KEY_PAGE_UP;
    case XKB_KEY_Page_Down: return KEY_PAGE_DOWN;
    case XKB_KEY_space: return ' ';
    default: break;
    }
    int us = xkb_name_to_us(xkb_keymap_key_get_name(g_xkb_keymap, code));
    if (us) return us;
    /* No known position (virtual keyboards): go by the character. */
    if (sym >= XKB_KEY_KP_0 && sym <= XKB_KEY_KP_9) return '0' + (int)(sym - XKB_KEY_KP_0);
    if (sym >= 0x20 && sym <= 0x7e) return (int)sym;
    return 0;
}

static bool wl_key_label(char us, char out[CURUK_LABEL_MAX])
{
    if (!g_xkb_keymap || !g_xkb_state) return false;
    xkb_keycode_t max = xkb_keymap_max_keycode(g_xkb_keymap);
    for (xkb_keycode_t code = xkb_keymap_min_keycode(g_xkb_keymap); code <= max; code++) {
        if (xkb_name_to_us(xkb_keymap_key_get_name(g_xkb_keymap, code)) != us) continue;
        const xkb_keysym_t *syms;
        xkb_layout_index_t layout = xkb_state_key_get_layout(g_xkb_state, code);
        return xkb_keymap_key_get_syms_by_level(g_xkb_keymap, code, layout, 0, &syms) == 1 &&
            xkb_keysym_to_utf8(syms[0], out, CURUK_LABEL_MAX) > 1 && (unsigned char)out[0] > ' ' &&
            label_font_has(out);
    }
    return false;
}

static void kb_key(void *data, struct wl_keyboard *kb, uint32_t serial,
    uint32_t time, uint32_t key, uint32_t state)
{
    (void)data; (void)kb; (void)serial; (void)time;
    if (!g_xkb_state || !panel_active)
        return;
    if (state == WL_KEYBOARD_KEY_STATE_RELEASED) {
        int up = xkb_to_panel(xkb_state_key_get_one_sym(g_xkb_state, key + 8), key + 8);
        if (up) panel_key_up(up);
        return;
    }
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED)
        return;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(g_xkb_state, key + 8);
    int translated = xkb_to_panel(sym, key + 8);
    if (!translated) {
        char buf[8];
        int n = xkb_state_key_get_utf8(g_xkb_state, key + 8, buf, sizeof buf);
        if (n > 0 && (unsigned char)buf[0] >= 0x20 && (unsigned char)buf[0] <= 0x7e)
            translated = (unsigned char)buf[0];
    }
    if (translated)
        panel_key(translated | (xkb_state_mod_name_is_active(g_xkb_state, XKB_MOD_NAME_SHIFT,
            XKB_STATE_MODS_EFFECTIVE) > 0 ? KEY_SHIFT : 0));
}

static const struct wl_keyboard_listener kb_listener = {
    .keymap = kb_keymap, .enter = kb_enter, .leave = kb_leave,
    .key = kb_key, .modifiers = kb_modifiers, .repeat_info = kb_repeat,
};

static void seat_caps(void *data, struct wl_seat *seat, uint32_t caps)
{
    (void)data;
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !g_keyboard) {
        g_keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(g_keyboard, &kb_listener, NULL);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && g_keyboard) {
        wl_keyboard_destroy(g_keyboard);
        g_keyboard = NULL;
    }
}

static void seat_name(void *data, struct wl_seat *seat, const char *name)
{ (void)data; (void)seat; (void)name; }

static const struct wl_seat_listener seat_listener = { .capabilities = seat_caps, .name = seat_name };

static void
registry_global(void *data, struct wl_registry *registry, uint32_t name,
                const char *interface, uint32_t version)
{
    (void)data;
    seen_registry = true;
    if (strcmp(interface, wl_compositor_interface.name) == 0) {
        seen_compositor = true;
        g_compositor = wl_registry_bind(registry, name, &wl_compositor_interface, version < 4 ? version : 4);
    } else if (strcmp(interface, wl_shm_interface.name) == 0) {
        seen_shm = true;
        g_shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    } else if (strcmp(interface, wl_seat_interface.name) == 0) {
        seen_seat = true;
        g_seat = wl_registry_bind(registry, name, &wl_seat_interface, version < 5 ? version : 5);
        /* Listen at bind: KWin sends capabilities once, during the next
           roundtrip; a later listener misses it and no keyboard exists. */
        wl_seat_add_listener(g_seat, &seat_listener, NULL);
    } else if (strcmp(interface, wl_output_interface.name) == 0) {
        Output *o = calloc(1, sizeof *o);
        if (!o) return;
        o->global = name;
        o->wl = wl_registry_bind(registry, name, &wl_output_interface, version < 2 ? version : 2);
        wl_output_add_listener(o->wl, &output_listener, o);
        o->next = g_outputs;
        g_outputs = o;
        output_bind_xdg(o);
        seen_output = true;
    } else if (strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
        seen_layer_shell = true;
        g_layer_shell = wl_registry_bind(registry, name, &zwlr_layer_shell_v1_interface, 1);
    } else if (strcmp(interface, zwlr_virtual_pointer_manager_v1_interface.name) == 0) {
        seen_vpm = true;
        g_vpm = wl_registry_bind(registry, name, &zwlr_virtual_pointer_manager_v1_interface, version < 2 ? version : 2);
    } else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
        seen_xdg_wm_base = true;
        g_xdg_wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, version < 3 ? version : 3);
        xdg_wm_base_add_listener(g_xdg_wm_base, &xdg_wm_base_listener, NULL);
    } else if (strcmp(interface, zxdg_output_manager_v1_interface.name) == 0) {
        g_xdg_output_mgr = wl_registry_bind(registry, name, &zxdg_output_manager_v1_interface, version < 3 ? version : 3);
        for (Output *o = g_outputs; o; o = o->next) output_bind_xdg(o);
    } else if (strcmp(interface, wp_viewporter_interface.name) == 0) {
        g_viewporter = wl_registry_bind(registry, name, &wp_viewporter_interface, 1);
    } else if (strcmp(interface, wp_fractional_scale_manager_v1_interface.name) == 0) {
        g_frac_mgr = wl_registry_bind(registry, name, &wp_fractional_scale_manager_v1_interface, 1);
    }
}

/* An unplugged monitor. A pointer still mapped to it crashed Sway on the next
   click, and a stale output kept the portal route refusing. */
static void registry_remove(void *data, struct wl_registry *r, uint32_t name)
{
    (void)data; (void)r;
    Output **at = &g_outputs;
    while (*at && (*at)->global != name) at = &(*at)->next;
    Output *o = *at;
    if (!o) return;
    if (g_overlay.output == o) {
        panel_close();
        overlay_destroy(); /* the panel may not be open yet */
    }
    if (pointer_output == o) {
        zwlr_virtual_pointer_v1_destroy(g_vptr);
        g_vptr = NULL;
        pointer_output = NULL;
    }
    *at = o->next;
    if (g_active_output == o) g_active_output = g_outputs;
    output_destroy(o);
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global, .global_remove = registry_remove,
};

static void
buffer_release(void *data, struct wl_buffer *buffer)
{
    ShmBuffer *b = data;
    (void)buffer;
    if (!b) return;
    b->busy = false;
}

static const struct wl_buffer_listener buffer_listener = { .release = buffer_release };

/* Single buffer teardown: listener detaches with the buffer, then cairo (which
   only references the mapping), pool, mapping. Uses only b, no globals. */
void
buffer_free(ShmBuffer *b)
{
    if (b->cr) cairo_destroy(b->cr);
    if (b->cairo_surface) cairo_surface_destroy(b->cairo_surface);
    if (b->buffer) wl_buffer_destroy(b->buffer);
    if (b->pool) wl_shm_pool_destroy(b->pool);
    if (b->data && b->size) munmap(b->data, b->size);
    memset(b, 0, sizeof *b);
}

static bool
buffer_alloc(ShmBuffer *b, int width, int height, int stride)
{
    memset(b, 0, sizeof *b);
    if (stride <= 0 || height <= 0 || (long long)stride < (long long)width * 4) return false;
    if ((size_t)height > SIZE_MAX / (size_t)stride) return false;
    size_t size = (size_t)stride * (size_t)height;
    /* wl_shm.create_pool and mmap take a signed byte count: cap before either. */
    if (size == 0 || size > (size_t)INT32_MAX) return false;
    int fd = create_shm_file(size);
    if (fd < 0) return false;
    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) { close(fd); return false; }
    b->data = data;
    b->size = size;
    b->w = width;
    b->h = height;
    /* The fd only backs mmap and the pool creation request; the pool handle
       keeps the backing alive, so close it now and keep no fd in state. */
    b->pool = wl_shm_create_pool(g_shm, fd, (int32_t)size);
    close(fd);
    if (!b->pool) goto fail;
    b->buffer = wl_shm_pool_create_buffer(b->pool, 0, width, height, stride, WL_SHM_FORMAT_ARGB8888);
    if (!b->buffer) goto fail;
    wl_buffer_add_listener(b->buffer, &buffer_listener, b);
    b->cairo_surface = cairo_image_surface_create_for_data(b->data, CAIRO_FORMAT_ARGB32,
                                                           width, height, stride);
    if (cairo_surface_status(b->cairo_surface) != CAIRO_STATUS_SUCCESS) goto fail;
    b->cr = cairo_create(b->cairo_surface);
    if (cairo_status(b->cr) != CAIRO_STATUS_SUCCESS) goto fail;
    return true;
fail:
    buffer_free(b);
    return false;
}

/* Layer-shell overlay (wlroots route): fullscreen layer surface on the
   chosen output, keyboard-interactive, empty input region. */
static bool
overlay_create_layer(Output *output)
{
    if (!output || !g_compositor || !g_shm || !g_layer_shell) return false;
    if (output->w <= 0 || output->h <= 0 || output->w > INT_MAX / 4) return false;
    int stride = output->w * 4;
    if ((size_t)output->h > SIZE_MAX / (size_t)stride) return false;
    if ((size_t)stride * (size_t)output->h > (size_t)INT32_MAX) return false;
    overlay_destroy();
    /* Buffers are allocated on first redraw, at the surface's device scale. */
    g_overlay.role = WL_OVERLAY_LAYER;
    g_overlay.surface = wl_compositor_create_surface(g_compositor);
    if (!g_overlay.surface) { overlay_destroy(); return false; }
    overlay_scale_init(output);
    g_overlay.layer_surface = zwlr_layer_shell_v1_get_layer_surface(g_layer_shell,
        g_overlay.surface, output->wl, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "curuk");
    if (!g_overlay.layer_surface) { overlay_destroy(); return false; }
    zwlr_layer_surface_v1_set_anchor(g_overlay.layer_surface,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_size(g_overlay.layer_surface, (uint32_t)output->w, (uint32_t)output->h);
    zwlr_layer_surface_v1_set_keyboard_interactivity(g_overlay.layer_surface, 1);
    {
        struct wl_region *empty = wl_compositor_create_region(g_compositor);
        if (empty) {
            wl_surface_set_input_region(g_overlay.surface, empty);
            wl_region_destroy(empty);
        }
    }
    zwlr_layer_surface_v1_add_listener(g_overlay.layer_surface, &layer_listener, &g_overlay);
    g_overlay.width = output->w;
    g_overlay.height = output->h;
    g_overlay.ox = output->x;
    g_overlay.oy = output->y;
    g_overlay.output = output;
    g_overlay.visible = true;
    g_overlay.keyboard_focus = false;
    /* Commit surface properties and wait for the compositor's first configure
       before reporting success; a buffer is only attached after that event.
       Events delivered meanwhile are dispatched normally (including releases). */
    wl_surface_commit(g_overlay.surface);
    int guard = 0;
    while (!g_overlay.configured && g_overlay.surface && guard++ < 16) {
        if (wl_display_dispatch(g_display) < 0) break;
    }
    if (!g_overlay.configured) {
        overlay_destroy();
        return false;
    }
    return true;
}

/* Standard xdg-shell overlay: a fullscreen toplevel on the chosen output.
   Needs no layer-shell; input comes from the RemoteDesktop portal. Mapped
   only after the portal session is ready, so the surface exists only with
   consented input. Compositor decides the size; the first fullscreen
   configure that names one flips configured=true. */
static bool
overlay_create_xdg(Output *output)
{
    if (!output || !g_compositor || !g_shm || !g_xdg_wm_base) return false;
    overlay_destroy();
    g_overlay.role = WL_OVERLAY_XDG;
    g_overlay.output = output;
    g_overlay.width = 0;
    g_overlay.height = 0;
    g_overlay.surface = wl_compositor_create_surface(g_compositor);
    if (!g_overlay.surface) { overlay_destroy(); return false; }
    overlay_scale_init(output);
    g_overlay.xdg_surface = xdg_wm_base_get_xdg_surface(g_xdg_wm_base, g_overlay.surface);
    if (!g_overlay.xdg_surface) { overlay_destroy(); return false; }
    xdg_surface_add_listener(g_overlay.xdg_surface, &xdg_surface_listener, &g_overlay);
    g_overlay.xdg_toplevel = xdg_surface_get_toplevel(g_overlay.xdg_surface);
    if (!g_overlay.xdg_toplevel) { overlay_destroy(); return false; }
    xdg_toplevel_add_listener(g_overlay.xdg_toplevel, &xdg_toplevel_listener, &g_overlay);
    xdg_toplevel_set_title(g_overlay.xdg_toplevel, "curuk");
    xdg_toplevel_set_app_id(g_overlay.xdg_toplevel, "curuk");
    /* Maximized, not fullscreen: GNOME 50 drew a fullscreen overlay opaque
       black and routed portal scroll to it; a maximized one with an empty
       input region stays transparent and lets scroll reach the app. */
    xdg_toplevel_set_maximized(g_overlay.xdg_toplevel);
    {
        struct wl_region *empty = wl_compositor_create_region(g_compositor);
        if (empty) {
            wl_surface_set_input_region(g_overlay.surface, empty);
            wl_region_destroy(empty);
        }
    }
    wl_surface_commit(g_overlay.surface);
    int guard = 0;
    while (!g_overlay.configured && g_overlay.surface && guard++ < 16) {
        if (wl_display_dispatch(g_display) < 0) break;
    }
    if (!g_overlay.configured) {
        overlay_destroy();
        return false;
    }
    g_overlay.visible = true;
    return true;
}

/* Acquire a free buffer: front first, then the other, allocating the second
   buffer on demand. Returns NULL when both are busy (request is coalesced). */
static ShmBuffer *
overlay_buffer_acquire(Overlay *ov)
{
    for (int n = 0; n < OVERLAY_BUFFERS; n++) {
        int idx = (ov->front + n) % OVERLAY_BUFFERS;
        ShmBuffer *b = &ov->buffers[idx];
        if (b->busy) continue;
        int bw, bh;
        overlay_buffer_size(ov, &bw, &bh);
        if (bw <= 0 || bh <= 0 || bw > INT_MAX / 4) return NULL;
        if (b->buffer && (b->w != bw || b->h != bh))
            buffer_free(b);
        if (!b->buffer && !buffer_alloc(b, bw, bh, bw * 4))
            continue;
        ov->front = idx;
        return b;
    }
    return NULL;
}

/* Logical rect to the covering buffer-pixel box, clamped to the buffer. */
static void
buffer_box(Rect r, double kx, double ky, int bw, int bh, int *x0, int *y0, int *x1, int *y1)
{
    *x0 = (int)floor(r.x * kx);
    *y0 = (int)floor(r.y * ky);
    *x1 = (int)ceil((r.x + r.w) * kx);
    *y1 = (int)ceil((r.y + r.h) * ky);
    if (*x0 < 0) *x0 = 0;
    if (*y0 < 0) *y0 = 0;
    if (*x1 > bw) *x1 = bw;
    if (*y1 > bh) *y1 = bh;
}

static void
overlay_redraw_internal(void)
{
    if (!g_overlay.visible || !g_overlay.surface || !g_overlay.output)
        return;
    if (g_overlay.width <= 0 || g_overlay.height <= 0) {
        g_overlay.redraw_pending = true;
        return;
    }
    ShmBuffer *b = overlay_buffer_acquire(&g_overlay);
    if (!b || !b->cr) {
        /* Both buffers in flight: keep only the newest request; a release
           clears busy and the core loop draws the pending frame. */
        g_overlay.redraw_pending = true;
        return;
    }
    g_overlay.redraw_pending = false;
    /* Repaint only this buffer's stale marks plus the new frame, and damage
       that plus the frame on screen. At 5K a full clear and upload is ~59 MB
       per key; a zoomed grid step touches a fraction of it. */
    Rect all = { 0, 0, g_overlay.width, g_overlay.height };
    Rect now = panel_extent();
    now.x -= g_overlay.ox;
    now.y -= g_overlay.oy;
    bool full = g_overlay.shown_w != g_overlay.width || g_overlay.shown_h != g_overlay.height ||
                g_overlay.shown_bw != b->w || g_overlay.shown_bh != b->h;
    double kx = (double)b->w / g_overlay.width, ky = (double)b->h / g_overlay.height;
    int x0, y0, x1, y1, d0, e0, d1, e1;
    /* A new buffer has no backdrop outside the marks yet. */
    bool fresh = b->painted.w <= 0;
    buffer_box(full || fresh ? all : rect_union(b->painted, now), kx, ky, b->w, b->h, &x0, &y0, &x1, &y1);
    buffer_box(full ? all : rect_union(rect_union(b->painted, now), g_overlay.shown),
               kx, ky, b->w, b->h, &d0, &e0, &d1, &e1);
    cairo_reset_clip(b->cr);
    cairo_identity_matrix(b->cr);
    if (x1 > x0 && y1 > y0) {
        cairo_rectangle(b->cr, x0, y0, x1 - x0, y1 - y0);
        cairo_clip(b->cr);
        cairo_scale(b->cr, kx, ky);
        cairo_save(b->cr);
        cairo_set_operator(b->cr, CAIRO_OPERATOR_SOURCE);
        set_argb(b->cr, (uint32_t)PANEL_SCRIM_ALPHA << 24);
        cairo_paint(b->cr);
        cairo_restore(b->cr);
        cairo_set_operator(b->cr, CAIRO_OPERATOR_OVER);
        draw_cr = b->cr;
        Rect screen = { g_overlay.output->x, g_overlay.output->y, g_overlay.output->w, g_overlay.output->h };
        panel_draw(screen);
        draw_cr = NULL;
    }
    cairo_surface_flush(b->cairo_surface);
    b->painted = now;
    g_overlay.shown = now;
    g_overlay.shown_w = g_overlay.width;
    g_overlay.shown_h = g_overlay.height;
    g_overlay.shown_bw = b->w;
    g_overlay.shown_bh = b->h;
    b->busy = true;
    wl_surface_attach(g_overlay.surface, b->buffer, 0, 0);
    if (g_overlay.viewport)
        wp_viewport_set_destination(g_overlay.viewport, g_overlay.width, g_overlay.height);
    else if (wl_surface_get_version(g_overlay.surface) >= WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION)
        wl_surface_set_buffer_scale(g_overlay.surface, b->w / g_overlay.width);
    if (d1 > d0 && e1 > e0) {
        if (wl_surface_get_version(g_overlay.surface) >= WL_SURFACE_DAMAGE_BUFFER_SINCE_VERSION)
            wl_surface_damage_buffer(g_overlay.surface, d0, e0, d1 - d0, e1 - e0);
        else
            wl_surface_damage(g_overlay.surface, (int)floor(d0 / kx), (int)floor(e0 / ky),
                              (int)ceil((d1 - d0) / kx) + 1, (int)ceil((e1 - e0) / ky) + 1);
    }
    wl_surface_commit(g_overlay.surface);
    wl_display_flush(g_display);
}

/* --- input: wlroots virtual pointer or the RemoteDesktop portal --- */

static bool
portal_input_ready(void)
{
    return g_portal && portal_ready(g_portal);
}

/* Portal path accepts only a single output at the origin whose logical size
   matches the negotiated stream. Anything else is rejected before any
   overlay or input action. */
static bool
portal_layout_ok(const Output *o)
{
    if (!o || !o->configured || o->x != 0 || o->y != 0 || o->w <= 0 || o->h <= 0)
        return false;
    for (const Output *c = g_outputs; c; c = c->next)
        if (c != o && c->configured) return false;
    return true;
}

static bool
map_pointer(Output *output)
{
    if (!output || !g_vpm) return false;
    bool can_map = zwlr_virtual_pointer_manager_v1_get_version(g_vpm) >=
        ZWLR_VIRTUAL_POINTER_MANAGER_V1_CREATE_VIRTUAL_POINTER_WITH_OUTPUT_SINCE_VERSION;
    if (g_vptr && (!can_map || pointer_output == output)) return true;
    struct zwlr_virtual_pointer_v1 *pointer = can_map
        ? zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(g_vpm, g_seat, output->wl)
        : zwlr_virtual_pointer_manager_v1_create_virtual_pointer(g_vpm, g_seat);
    if (!pointer) return false;
    if (g_vptr) zwlr_virtual_pointer_v1_destroy(g_vptr);
    g_vptr = pointer;
    pointer_output = can_map ? output : NULL;
    return true;
}

/* Clamp a requested point into the compositor's desktop (the union of all
   outputs' bounds; the layer route relied on the same union).*/
static bool
clamp_to_desktop(double *x, double *y)
{
    Output *o = pick_output();
    if (!o || o->w <= 0 || o->h <= 0) return false;
    double left = o->x, top = o->y, right = left + o->w, bottom = top + o->h;
    for (Output *c = g_outputs; c; c = c->next) {
        if (!c->configured || c->w <= 0 || c->h <= 0) continue;
        if (c->x < left) left = c->x;
        if (c->y < top) top = c->y;
        if ((double)c->x + c->w > right) right = (double)c->x + c->w;
        if ((double)c->y + c->h > bottom) bottom = (double)c->y + c->h;
    }
    double px = *x < left ? left : *x >= right ? right - 1 : *x;
    double py = *y < top ? top : *y >= bottom ? bottom - 1 : *y;
    *x = px;
    *y = py;
    return true;
}

static bool
move_pointer(double x, double y)
{
    if (!clamp_to_desktop(&x, &y))
        return false;
    if (portal_input_ready()) {
        if (!portal_layout_ok(g_active_output) || !portal_layout_ok(pick_output()))
            return false;
        if (!portal_move(g_portal, x, y))
            return false;
        g_cursor = (Point){ x, y };
        return true;
    }
    Output *o = pick_output();
    for (Output *c = g_outputs; c; c = c->next) {
        if (x >= c->x && x < c->x + c->w && y >= c->y && y < c->y + c->h) { o = c; break; }
    }
    if (!o || o->w <= 0 || o->h <= 0 || !map_pointer(o))
        return false;
    double left = o->x, top = o->y, right = left + o->w, bottom = top + o->h;
    if (!pointer_output) {
        for (Output *c = g_outputs; c; c = c->next) {
            if (!c->configured) continue;
            if (c->x < left) left = c->x;
            if (c->y < top) top = c->y;
            if ((double)c->x + c->w > right) right = (double)c->x + c->w;
            if ((double)c->y + c->h > bottom) bottom = (double)c->y + c->h;
        }
    }
    zwlr_virtual_pointer_v1_motion_absolute(g_vptr, now_ms(),
        (uint32_t)(x - left), (uint32_t)(y - top),
        (uint32_t)(right - left), (uint32_t)(bottom - top));
    zwlr_virtual_pointer_v1_frame(g_vptr);
    wl_display_flush(g_display);
    g_cursor = (Point){ x, y };
    g_active_output = o;
    return true;
}

/* GNOME 50: a portal click sent while the xdg overlay still held focus lost or
   delayed its release until the next map. Clicks close the grid anyway, so
   unmap it first and let the compositor process that before any button. */
static void unmap_xdg_overlay(void)
{
    if (g_overlay.role != WL_OVERLAY_XDG || !g_overlay.surface) return;
    overlay_destroy();
    wl_display_roundtrip(g_display);
}

static void wl_mouse_move(double x, double y) { (void)move_pointer(x, y); }
static void wl_mouse_position(Point *p) { if (p) *p = g_cursor; }

static void wl_mouse_click(MouseBtn btn, double x, double y)
{
    if (portal_input_ready()) {
        if (!portal_layout_ok(g_active_output) || !portal_layout_ok(pick_output()))
            return;
        unmap_xdg_overlay();
        if (portal_click(g_portal, btn, x, y))
            g_cursor = (Point){ x, y };
        return;
    }
    if (!move_pointer(x, y)) return;
    uint32_t button = btn == MOUSE_RIGHT ? 0x111 : btn == MOUSE_MIDDLE ? 0x112 : 0x110;
    uint32_t t = now_ms();
    zwlr_virtual_pointer_v1_button(g_vptr, t, button, WL_POINTER_BUTTON_STATE_PRESSED);
    zwlr_virtual_pointer_v1_button(g_vptr, t, button, WL_POINTER_BUTTON_STATE_RELEASED);
    zwlr_virtual_pointer_v1_frame(g_vptr);
    wl_display_flush(g_display);
}

/* Scoped left press at the anchor, held absolute move to the drop point,
   release at the drop point; always released once pressed. */
static bool wl_mouse_drag(double x0, double y0, double x1, double y1)
{
    if (portal_input_ready()) {
        if (!portal_layout_ok(g_active_output) || !portal_layout_ok(pick_output()))
            return false;
        unmap_xdg_overlay();
        return portal_drag(g_portal, x0, y0, x1, y1);
    }
    if (!move_pointer(x0, y0)) return false;
    uint32_t t = now_ms();
    zwlr_virtual_pointer_v1_button(g_vptr, t, 0x110, WL_POINTER_BUTTON_STATE_PRESSED);
    zwlr_virtual_pointer_v1_frame(g_vptr);
    wl_display_flush(g_display);
    bool ok = move_pointer(x1, y1);
    t = now_ms();
    zwlr_virtual_pointer_v1_button(g_vptr, t, 0x110, WL_POINTER_BUTTON_STATE_RELEASED);
    zwlr_virtual_pointer_v1_frame(g_vptr);
    wl_display_flush(g_display);
    return ok;
}

static void wl_mouse_dclick(double x, double y)
{
    if (portal_input_ready()) {
        if (!portal_layout_ok(g_active_output) || !portal_layout_ok(pick_output()))
            return;
        unmap_xdg_overlay();
        if (portal_dclick(g_portal, x, y))
            g_cursor = (Point){ x, y };
        return;
    }
    wl_mouse_click(MOUSE_LEFT, x, y);
    wl_mouse_click(MOUSE_LEFT, x, y);
}

static void wl_mouse_scroll(double dx, double dy)
{
    if (portal_input_ready()) {
        if (!portal_layout_ok(g_active_output) || !portal_layout_ok(pick_output()))
            return;
        /* xdp-kde <= 6.8.4 sends fake_input axis(VERTICAL, -dy); Mutter treats +dy as down.
           Drop once xdp-kde ships its libei scroll path (master, unreleased 2026-12). */
        (void)portal_scroll(g_portal, dx, g_layer_shell ? -dy : dy);
        return;
    }
    if (!g_vptr && !map_pointer(pick_output())) return; /* its monitor was unplugged */
    uint32_t t = now_ms();
    if (dy != 0.0)
        zwlr_virtual_pointer_v1_axis(g_vptr, t, WL_POINTER_AXIS_VERTICAL_SCROLL,
                                     wl_fixed_from_double(dy * 15.0));
    if (dx != 0.0)
        zwlr_virtual_pointer_v1_axis(g_vptr, t, WL_POINTER_AXIS_HORIZONTAL_SCROLL,
                                     wl_fixed_from_double(dx * 15.0));
    zwlr_virtual_pointer_v1_frame(g_vptr);
    wl_display_flush(g_display);
}

/* panel_open() calls panel_acquire() then panel_draw() in one activation.
   acquire only prepares the surface; the single frame comes from panel_draw(). */
static void wl_panel_acquire(void)
{
    if (panel_active && portal_input_ready()) {
        reshow = true; /* wl_run finishes it once the queued click is out */
        reshow_at = now_ms() + RESHOW_SETTLE_MS;
        return;
    }
    Output *o = pick_output();
    if (!o) return;
    /* wlroots fast path (layer-shell + virtual pointer) is unchanged and never
       consults the portal. Any route without it needs a ready portal session
       on one configured output at 0,0 matching the negotiated stream; checked
       before any overlay is created. */
    bool wlroots = g_layer_shell && g_vpm;
    if (!wlroots) {
        if (!portal_input_ready()) {
            LOG_WARN("Wayland: portal session not ready; refusing overlay");
            panel_close();
            return;
        }
        if (!portal_layout_ok(o)) {
            LOG_WARN("Wayland: portal needs exactly one configured output at 0,0; refusing overlay");
            panel_close();
            return;
        }
    }
    g_active_output = o;
    if (g_overlay.surface && g_overlay.output == o && g_overlay.configured) {
        panel_active = true;
        g_overlay.visible = true;
        return;
    }
    /* Route selection is by protocol: layer-shell + virtual pointer is the
       wlroots route. Without layer-shell (GNOME) the standard xdg-shell
       fullscreen overlay is used, and only with a ready portal input session:
       without consented input the grid is refused rather than shown inert. */
    bool ok = false;
    if (wlroots) {
        ok = overlay_create_layer(o);
    } else if (g_layer_shell && portal_input_ready()) {
        /* KWin advertises layer-shell but no virtual pointer; the portal
           provides input while the overlay stays a layer surface. Checked
           before xdg-shell, which KWin also advertises. */
        ok = overlay_create_layer(o);
    } else if (g_xdg_wm_base && portal_input_ready()) {
        ok = overlay_create_xdg(o);
    }
    if (!ok) {
        panel_active = false;
        LOG_WARN("Wayland overlay unavailable"); /* the output itself may be gone */
        panel_close();
        return;
    }
    panel_active = true;
}

/* Single teardown hook: panel_open() closes via panel_release() only. */
static void wl_panel_release(void)
{
    panel_active = reshow = false;
    overlay_destroy();
}

static bool animating;
static uint32_t frame_at, frame_ms;

static void wl_panel_animate(bool on)
{
    int32_t hz = g_active_output ? g_active_output->refresh / 1000 : 0;
    animating = on;
    /* One less than the refresh interval: drawing and poll() add about 1 ms. */
    frame_ms = hz > 100 && hz <= 500 ? 1000u / (uint32_t)hz - 1 : 8;
    frame_at = now_ms();
}

/* Move one frame when it is due; returns the poll timeout until the next. */
static int glide_step(void)
{
    uint32_t now = now_ms(), dt = now - frame_at;
    if (animating && dt >= frame_ms) {
        frame_at = now;
        panel_tick(dt / 1000.0);
        dt = 0;
    }
    return animating ? (int)(frame_ms - dt) : -1;
}

static void wl_panel_draw(Rect rect) { (void)rect; if (panel_active) overlay_redraw_internal(); }
/* Keyboard focus on the grid surface is the Wayland equivalent of frontmost:
   without it the layer surface no longer receives keys, so core actions are
   refused and the grid is closed. */
static bool wl_panel_frontmost(void)
{
    if (!panel_active) return false;
    if (g_overlay.role == WL_OVERLAY_XDG)
        return g_overlay.keyboard_focus || g_overlay.configured;
    return g_overlay.keyboard_focus;
}

/* Wayland has no global grab; the desktop binds `curuk panel` instead. */
static bool wl_rebind(const char *keys) { (void)keys; return true; }

static unsigned long
hash_output(const Output *o)
{
    unsigned long h = 14695981039346656037UL;
    int vals[4] = { o->x, o->y, o->w, o->h };
    for (int i = 0; i < 4; i++) {
        unsigned char bytes[sizeof(int)];
        memcpy(bytes, &vals[i], sizeof bytes);
        for (size_t j = 0; j < sizeof bytes; j++)
            h = (h ^ bytes[j]) * 1099511628211UL;
    }
    return h;
}

static bool wl_panel_scope(CurukScope *scope)
{
    /* The session is over once the user stops it or the monitors change. Opening
       the grid is the user's own act, so it may ask for consent again. */
    if (g_portal && g_mode != MODE_PANEL && !portal_input_ready())
        portal_start(g_portal);
    Output *o = pick_output();
    if (!o || !o->configured || !scope) return false;
    memset(scope, 0, sizeof *scope);
    int n = snprintf(scope->app, sizeof scope->app, "wayland:%d,%d", o->x, o->y);
    if (n <= 0 || (size_t)n >= sizeof scope->app) return false;
    scope->x = o->x; scope->y = o->y; scope->w = o->w; scope->h = o->h;
    /* xdg route (GNOME): the grid covers the work area the maximized overlay
       is given. Its first configure arrives before any buffer is attached, so
       nothing is shown and the pointer is not moved here. */
    if (!g_layer_shell && g_xdg_wm_base && portal_input_ready()) {
        if (!(g_overlay.role == WL_OVERLAY_XDG && g_overlay.surface &&
              g_overlay.output == o && g_overlay.configured) && !overlay_create_xdg(o))
            return false;
        scope->x = g_overlay.ox; scope->y = g_overlay.oy;
        scope->w = g_overlay.width; scope->h = g_overlay.height;
    }
    scope->identity = (uintptr_t)hash_output(o);
    scope->pid = 1;
    return true;
}

static void wl_quit(void) { g_running = false; }

static void wl_screen_bounds(Point at, Rect *r)
{
    Output *o = NULL;
    if (!r) return;
    for (Output *c = g_outputs; c && !o; c = c->next)
        if (at.x >= c->x && at.x < c->x + c->w && at.y >= c->y && at.y < c->y + c->h)
            o = c;
    if (!o) o = pick_output();
    if (!o) { memset(r, 0, sizeof *r); return; }
    *r = (Rect){ o->x, o->y, o->w, o->h };
}

static void wl_dispatch(void)
{
    if (wl_display_dispatch(g_display) < 0)
        g_running = false;
}

/* A new surface, because the clicked window now holds the keyboard focus. */
static void reshow_step(void)
{
    if (portal_busy(g_portal)) {
        reshow_at = now_ms() + RESHOW_SETTLE_MS;
    } else if ((int32_t)(now_ms() - reshow_at) >= 0) {
        reshow = panel_active = false;
        overlay_destroy();
        wl_panel_acquire();
        overlay_redraw_internal();
    }
}

static void wl_run(void)
{
    int ipcfd = ipc_server_fd();
    int wlfd = wl_display_get_fd(g_display);
    struct pollfd fds[2 + PORTAL_POLL_MAX];
    int nfds = 1;
    fds[0].fd = wlfd;
    fds[0].events = POLLIN;
    if (ipcfd >= 0) {
        fds[nfds].fd = ipcfd;
        fds[nfds].events = POLLIN;
        nfds++;
    }
    while (g_running) {
        if (g_portal) {
            /* Drain portal signals (session closed) and keep the portal
               mapping in step with live wl_output layout updates. */
            portal_dispatch(g_portal);
            if (portal_revoked(g_portal) && panel_active)
                panel_close();
        }
        /* A live layout change under a portal session (second output, moved
           or resized) invalidates the stream mapping: close before any input. */
        if (g_portal && !portal_revoked(g_portal) && g_active_output &&
            portal_ready(g_portal) && !portal_layout_ok(g_active_output)) {
            LOG_WARN("Wayland: output layout changed; closing portal overlay");
            g_mode = MODE_IDLE;
            panel_close();
        }
        /* Both buffers may have been busy when a frame was requested; draw the
           newest state now that release events were dispatched. */
        if (g_overlay.visible && g_overlay.configured && g_overlay.redraw_pending)
            overlay_redraw_internal();
        int timeout = glide_step();
        if (reshow) {
            reshow_step();
            timeout = timeout < 0 ? 10 : timeout;
        }
        /* A roundtrip above may have queued events that poll() cannot see. */
        int queued = wl_display_dispatch_pending(g_display);
        if (queued < 0)
            break;
        if (queued > 0)
            continue;
        bool blocked = wl_display_flush(g_display) < 0 && errno == EAGAIN;
        fds[0].events = (short)(blocked ? POLLIN | POLLOUT : POLLIN);
        int n = nfds + portal_poll_prepare(g_portal, fds + nfds, &timeout);
        int polled = poll(fds, (nfds_t)n, timeout);
        portal_poll_check(g_portal, polled < 0 ? NULL : fds + nfds);
        if (polled < 0)
            continue;
        if (fds[0].revents & (POLLIN | POLLERR | POLLHUP))
            wl_dispatch();
        if (nfds > 1 && (fds[1].revents & (POLLIN | POLLERR | POLLHUP)))
            ipc_dispatch();
    }
}

static const struct platform_ops wl_ops = {
    .mouse_move = wl_mouse_move,
    .mouse_position = wl_mouse_position,
    .mouse_click = wl_mouse_click,
    .mouse_dclick = wl_mouse_dclick,
    .mouse_scroll = wl_mouse_scroll,
    .mouse_drag = wl_mouse_drag,
    .panel_acquire = wl_panel_acquire,
    .key_label = wl_key_label,
    .panel_release = wl_panel_release,
    .panel_draw = wl_panel_draw,
    .panel_animate = wl_panel_animate,
    .panel_frontmost = wl_panel_frontmost,
    .panel_scope = wl_panel_scope,
    .scope_is_output = true,
    .run = wl_run,
    .quit = wl_quit,
    .screen_bounds = wl_screen_bounds,
    .rebind = wl_rebind,
    .notify = xdg_shell_notify,
    .tray_show = xdg_shell_tray_show,
};

/* Name every required protocol missing from the actual registry globals. */
static void
report_missing_protocols(bool roundtrip_failed)
{
    const char *missing[8];
    int n = 0;
    if (!seen_registry) {
        if (roundtrip_failed)
            fprintf(stderr, "curuk: Wayland initialization failed: registry roundtrip failed\n");
        else
            fprintf(stderr, "curuk: Wayland compositor advertised no registry globals\n");
        return;
    }
    if (!seen_compositor) missing[n++] = wl_compositor_interface.name;
    if (!seen_shm) missing[n++] = wl_shm_interface.name;
    if (!seen_seat) missing[n++] = wl_seat_interface.name;
    if (!seen_output) missing[n++] = wl_output_interface.name;
    if (n > 0) {
        fprintf(stderr, "curuk: Wayland compositor lacks required interfaces:");
        for (int i = 0; i < n; i++)
            fprintf(stderr, " %s", missing[i]);
        fprintf(stderr, " (needs compositor, shm, seat, outputs)\n");
        return;
    }
    fprintf(stderr, "curuk: Wayland initialization failed: interfaces advertised but binding/setup failed\n");
}

bool platform_init_wayland(int argc, char **argv)
{
    (void)argc; (void)argv;
    g_display = wl_display_connect(NULL);
    if (!g_display) {
        fprintf(stderr, "curuk: cannot connect to Wayland display\n");
        return false;
    }
    seen_registry = seen_compositor = seen_shm = seen_seat = seen_output = false;
    seen_layer_shell = seen_vpm = seen_xdg_wm_base = false;
    g_xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    g_registry = wl_display_get_registry(g_display);
    bool roundtrip_failed = false;
    if (!g_xkb_ctx || !g_registry ||
        wl_registry_add_listener(g_registry, &registry_listener, NULL) < 0) {
        fprintf(stderr, "curuk: Wayland initialization failed: registry or xkb setup failed\n");
        wayland_cleanup();
        return false;
    }
    if (wl_display_roundtrip(g_display) < 0 || wl_display_roundtrip(g_display) < 0)
        roundtrip_failed = true;
    if (roundtrip_failed) {
        report_missing_protocols(true);
        wayland_cleanup();
        return false;
    }
    /* Registry is complete; failures below are missing routes or seat setup. */
    if (!g_compositor || !g_shm || !g_seat || !g_outputs) {
        report_missing_protocols(false);
        wayland_cleanup();
        return false;
    }
    if (wl_display_roundtrip(g_display) < 0) {
        fprintf(stderr, "curuk: Wayland initialization failed: seat setup failed\n");
        wayland_cleanup();
        return false;
    }
    g_active_output = first_output();
    /* Fast path unchanged: layer-shell compositors with virtual-pointer use
       it directly and never touch D-Bus. */
    bool wlroots = g_layer_shell && g_vpm && map_pointer(g_active_output);
    bool portal_refused = false; /* portal reached, session not started */
    if (!wlroots && g_xdg_wm_base && seen_xdg_wm_base) {
        g_portal = portal_create();
        if (!g_portal || !portal_start(g_portal)) {
            portal_refused = g_portal != NULL;
            if (g_portal) portal_destroy(g_portal);
            g_portal = NULL;
        }
    }
    if (!wlroots && !g_portal) {
        if (portal_refused)
            fprintf(stderr, "curuk: RemoteDesktop portal session not started (reason above); "
                    "no pointer input route\n");
        else if (seen_layer_shell && !seen_vpm)
            fprintf(stderr, "curuk: compositor advertises %s but no %s; "
                    "no supported pointer input route (KWin 6.3 case; needs a portal)\n",
                    zwlr_layer_shell_v1_interface.name, zwlr_virtual_pointer_manager_v1_interface.name);
        else if (!seen_layer_shell && seen_xdg_wm_base)
            fprintf(stderr, "curuk: compositor has %s but no %s; RemoteDesktop portal unavailable "
                    "(is xdg-desktop-portal and its GNOME/KDE backend running?)\n",
                    xdg_wm_base_interface.name, zwlr_layer_shell_v1_interface.name);
        else
            fprintf(stderr, "curuk: no Wayland input route: need %s + %s (wlroots) or %s + "
                    "org.freedesktop.portal.RemoteDesktop\n",
                    zwlr_layer_shell_v1_interface.name, zwlr_virtual_pointer_manager_v1_interface.name,
                    xdg_wm_base_interface.name);
        wayland_cleanup();
        return false;
    }
    if (g_active_output) {
        g_cursor.x = g_active_output->x + g_active_output->w / 2.0;
        g_cursor.y = g_active_output->y + g_active_output->h / 2.0;
    }
    if (wlroots)
        LOG_INFO("curuk %s ready (Linux/Wayland) — open via `curuk panel`", CURUK_VERSION);
    else
        LOG_INFO("curuk %s ready (Linux/Wayland, RemoteDesktop portal input + xdg-shell overlay) — open via `curuk panel`",
                 CURUK_VERSION);
    g_ops = &wl_ops;
    platform_draw_set(wl_fill, wl_rect, wl_text);
    xdg_shell_start();
    wl_run();
    xdg_shell_stop();
    wayland_cleanup();
    return true;
}
