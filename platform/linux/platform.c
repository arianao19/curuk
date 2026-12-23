#include "curuk.h"
#include "platform.h"
#include "panel.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void platform_init(int argc, char **argv)
{
    const char *backend = getenv("CURUK_BACKEND");
    const char *wayland = getenv("WAYLAND_DISPLAY");
    const char *display = getenv("DISPLAY");
    if (backend && strcmp(backend, "x11") == 0) { platform_init_x11(argc, argv); return; }
    if (backend && strcmp(backend, "wayland") == 0) {
        if (!platform_init_wayland(argc, argv)) exit(1);
        return;
    }
    if (wayland && wayland[0]) {
        if (platform_init_wayland(argc, argv)) return;
        /* Automatic fallback only; CURUK_BACKEND=wayland never reaches here. */
        if (display && display[0]) {
            fprintf(stderr, "curuk: Wayland unavailable (see missing interfaces above); falling back to X11 via DISPLAY. "
                    "X11 on XWayland has limited scope (X11 windows only, not native Wayland surfaces)\n");
        }
    }
    if (display && display[0]) { platform_init_x11(argc, argv); return; }
    fprintf(stderr, "curuk: no graphical backend available\n");
    exit(1);
}
