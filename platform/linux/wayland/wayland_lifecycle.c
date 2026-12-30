#define _POSIX_C_SOURCE 200809L

#include "wayland_internal.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int
create_shm_file(size_t size)
{
    char path[] = "/tmp/curuk-wayland-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0)
        return -1;
    unlink(path);
    if (ftruncate(fd, (off_t)size) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

void
overlay_destroy(void)
{
    g_overlay.configured = false;
    g_overlay.keyboard_focus = false;
    g_overlay.visible = false;
    g_overlay.redraw_pending = false;
    g_overlay.front = 0;
    g_overlay.xdg_fullscreen = false;
    g_overlay.xdg_size_known = false;
    g_overlay.xdg_w = 0;
    g_overlay.xdg_h = 0;
    for (int i = 0; i < OVERLAY_BUFFERS; i++)
        buffer_free(&g_overlay.buffers[i]);
    /* Role handles are ordered child-before-parent: the toplevel owns no
       destructor, but must be destroyed before its xdg_surface and wl_surface. */
    if (g_overlay.xdg_toplevel) xdg_toplevel_destroy(g_overlay.xdg_toplevel);
    if (g_overlay.xdg_surface) xdg_surface_destroy(g_overlay.xdg_surface);
    if (g_overlay.layer_surface) zwlr_layer_surface_v1_destroy(g_overlay.layer_surface);
    if (g_overlay.frac) wp_fractional_scale_v1_destroy(g_overlay.frac);
    if (g_overlay.viewport) wp_viewport_destroy(g_overlay.viewport);
    if (g_overlay.surface) wl_surface_destroy(g_overlay.surface);
    g_overlay.frac = NULL;
    g_overlay.viewport = NULL;
    g_overlay.xdg_toplevel = NULL;
    g_overlay.xdg_surface = NULL;
    g_overlay.layer_surface = NULL;
    g_overlay.surface = NULL;
    g_overlay.width = 0;
    g_overlay.height = 0;
    g_overlay.output = NULL;
    g_overlay.shown = (Rect){ 0, 0, 0, 0 };
    g_overlay.shown_w = g_overlay.shown_h = g_overlay.shown_bw = g_overlay.shown_bh = 0;
}

void
output_destroy(Output *o)
{
    if (o->xdg) zxdg_output_v1_destroy(o->xdg);
    if (o->wl) wl_output_destroy(o->wl);
    free(o);
}

static void outputs_destroy_all(void)
{
    Output *o = g_outputs;
    while (o) {
        Output *next = o->next;
        output_destroy(o);
        o = next;
    }
    g_outputs = NULL;
    g_active_output = NULL;
}

void
wayland_cleanup(void)
{
    overlay_destroy();
    if (g_portal) { portal_destroy(g_portal); g_portal = NULL; }
    if (g_vptr) { zwlr_virtual_pointer_v1_destroy(g_vptr); g_vptr = NULL; }
    if (g_keyboard) { wl_keyboard_destroy(g_keyboard); g_keyboard = NULL; }
    outputs_destroy_all();
    if (g_seat) { wl_seat_destroy(g_seat); g_seat = NULL; }
    if (g_vpm) { zwlr_virtual_pointer_manager_v1_destroy(g_vpm); g_vpm = NULL; }
    if (g_layer_shell) { zwlr_layer_shell_v1_destroy(g_layer_shell); g_layer_shell = NULL; }
    if (g_xdg_wm_base) { xdg_wm_base_destroy(g_xdg_wm_base); g_xdg_wm_base = NULL; }
    if (g_xdg_output_mgr) { zxdg_output_manager_v1_destroy(g_xdg_output_mgr); g_xdg_output_mgr = NULL; }
    if (g_viewporter) { wp_viewporter_destroy(g_viewporter); g_viewporter = NULL; }
    if (g_frac_mgr) { wp_fractional_scale_manager_v1_destroy(g_frac_mgr); g_frac_mgr = NULL; }
    if (g_shm) { wl_shm_destroy(g_shm); g_shm = NULL; }
    if (g_compositor) { wl_compositor_destroy(g_compositor); g_compositor = NULL; }
    if (g_registry) { wl_registry_destroy(g_registry); g_registry = NULL; }
    if (g_xkb_state) { xkb_state_unref(g_xkb_state); g_xkb_state = NULL; }
    if (g_xkb_keymap) { xkb_keymap_unref(g_xkb_keymap); g_xkb_keymap = NULL; }
    if (g_xkb_ctx) { xkb_context_unref(g_xkb_ctx); g_xkb_ctx = NULL; }
    if (g_display) { wl_display_disconnect(g_display); g_display = NULL; }
}
