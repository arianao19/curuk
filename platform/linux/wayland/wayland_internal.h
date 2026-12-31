#ifndef CURUK_WAYLAND_INTERNAL_H
#define CURUK_WAYLAND_INTERNAL_H

#include "curuk.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <cairo/cairo.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"

typedef struct Output Output;
struct Output {
    struct wl_output *wl;
    uint32_t global; /* registry name, to match global_remove */
    int32_t x, y, w, h;
    int32_t mode_w, mode_h, transform, scale;
    int32_t refresh; /* mHz, 0 if unknown */
    /* xdg-output logical geometry; wl_output mode/scale is wrong at fractional
       scales (Mutter/KWin report ceil(scale)). */
    struct zxdg_output_v1 *xdg;
    int32_t lx, ly, lw, lh;
    bool logical;
    bool configured;
    Output *next;
};

/* Two reusable shm buffers per overlay. The pool outlives its buffer handle:
   wl_buffer.release may arrive after the pool was created, so both are held
   until the overlay is destroyed. busy=1 from attach/commit until release;
   redraw_pending coalesces the newest frame request while both are busy. */
typedef struct {
    struct wl_buffer *buffer;
    struct wl_shm_pool *pool;
    void *data;
    size_t size;
    cairo_surface_t *cairo_surface;
    cairo_t *cr;
    int w, h; /* buffer pixels */
    bool busy;
    Rect painted; /* surface-local logical bounds of its non-clear pixels */
} ShmBuffer;

#define OVERLAY_BUFFERS 2

/* Layer = wlroots layer-shell overlay (virtual-pointer route).
   Xdg = standard fullscreen xdg_toplevel overlay (RemoteDesktop portal). */
typedef enum { WL_OVERLAY_LAYER = 0, WL_OVERLAY_XDG = 1 } OverlayRole;

typedef struct {
    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *xdg_toplevel;
    OverlayRole role;
    /* xdg clients learn geometry only from configure. xdg_w/xdg_h hold the
       compositor-chosen size; a buffer at that size is drawn on next acquire. */
    bool xdg_fullscreen;
    bool xdg_size_known;
    int xdg_w, xdg_h;
    ShmBuffer buffers[OVERLAY_BUFFERS];
    int front;
    int width, height;
    int ox, oy; /* global origin of the surface: output origin, or GNOME work area */
    double scale; /* buffer pixels per logical pixel */
    struct wp_viewport *viewport;
    struct wp_fractional_scale_v1 *frac;
    bool configured; /* received a layer configure; only then attach */
    bool keyboard_focus; /* wl_keyboard.enter on our surface until leave */
    bool visible;
    bool redraw_pending;
    Output *output;
    /* Last committed frame: its extent and the sizes it was drawn at. A size
       change (or 0 after destroy) forces a full repaint and damage. */
    Rect shown;
    int shown_w, shown_h, shown_bw, shown_bh;
} Overlay;

typedef struct Portal Portal;

extern struct wl_display *g_display;
extern struct wl_registry *g_registry;
extern struct wl_compositor *g_compositor;
extern struct wl_shm *g_shm;
extern struct wl_seat *g_seat;
extern struct wl_keyboard *g_keyboard;
extern struct zwlr_layer_shell_v1 *g_layer_shell;
extern struct zwlr_virtual_pointer_manager_v1 *g_vpm;
extern struct zwlr_virtual_pointer_v1 *g_vptr;
extern struct xdg_wm_base *g_xdg_wm_base;
extern struct zxdg_output_manager_v1 *g_xdg_output_mgr;
extern struct wp_viewporter *g_viewporter;
extern struct wp_fractional_scale_manager_v1 *g_frac_mgr;
extern struct xkb_context *g_xkb_ctx;
extern struct xkb_keymap *g_xkb_keymap;
extern struct xkb_state *g_xkb_state;
extern Output *g_outputs;
extern Output *g_active_output;
extern Overlay g_overlay;
extern Portal *g_portal;
extern bool g_running;
extern Point g_cursor;

int create_shm_file(size_t size);
void overlay_destroy(void);
void output_destroy(Output *o);
void buffer_free(ShmBuffer *b);
void wayland_cleanup(void);

/* portal.c: optional org.freedesktop.portal.RemoteDesktop input adapter over
   libportal + GIO. Pointer-only device set; Start carries user consent.
   Accepted only for a single configured wl_output at 0,0 whose logical size
   matches the one positive-sized stream; coordinates are composite output
   pixels in that output. Built only with CURUK_WITH_PORTAL=1; otherwise every
   call is a failing stub and g_portal stays NULL. */
/* GLib fds a portal adds to the Wayland poll; see portal_poll_prepare. */
#define PORTAL_POLL_MAX 8
struct pollfd;
#ifdef CURUK_WITH_PORTAL
Portal *portal_create(void);
void portal_destroy(Portal *p);
bool portal_ready(const Portal *p);
bool portal_revoked(const Portal *p);
bool portal_busy(const Portal *p); /* queued input not sent yet */
bool portal_start(Portal *p);
void portal_dispatch(Portal *p);
bool portal_move(Portal *p, double x, double y);
bool portal_button(Portal *p, MouseBtn btn, bool pressed, double x, double y);
bool portal_click(Portal *p, MouseBtn btn, double x, double y);
bool portal_dclick(Portal *p, double x, double y);
bool portal_scroll(Portal *p, double dx, double dy);
bool portal_drag(Portal *p, double x0, double y0, double x1, double y1);
/* Fills at most PORTAL_POLL_MAX fds and may lower *timeout_ms; every call is
   paired with portal_poll_check (fds NULL when poll failed). */
int portal_poll_prepare(Portal *p, struct pollfd *fds, int *timeout_ms);
void portal_poll_check(Portal *p, const struct pollfd *fds);
#else
static inline Portal *portal_create(void) { return NULL; }
static inline void portal_destroy(Portal *p) { (void)p; }
static inline bool portal_ready(const Portal *p) { (void)p; return false; }
static inline bool portal_revoked(const Portal *p) { (void)p; return false; } /* no portal */
static inline bool portal_busy(const Portal *p) { (void)p; return false; }
static inline bool portal_start(Portal *p) { (void)p; return false; }
static inline void portal_dispatch(Portal *p) { (void)p; }
static inline bool portal_move(Portal *p, double x, double y) { (void)p; (void)x; (void)y; return false; }
static inline bool portal_button(Portal *p, MouseBtn b, bool pr, double x, double y)
{ (void)p; (void)b; (void)pr; (void)x; (void)y; return false; }
static inline bool portal_click(Portal *p, MouseBtn b, double x, double y)
{ (void)p; (void)b; (void)x; (void)y; return false; }
static inline bool portal_dclick(Portal *p, double x, double y) { (void)p; (void)x; (void)y; return false; }
static inline bool portal_scroll(Portal *p, double dx, double dy) { (void)p; (void)dx; (void)dy; return false; }
static inline bool portal_drag(Portal *p, double x0, double y0, double x1, double y1)
{ (void)p; (void)x0; (void)y0; (void)x1; (void)y1; return false; }
static inline int portal_poll_prepare(Portal *p, struct pollfd *fds, int *timeout_ms)
{ (void)p; (void)fds; (void)timeout_ms; return 0; }
static inline void portal_poll_check(Portal *p, const struct pollfd *fds) { (void)p; (void)fds; }
#endif

#endif
