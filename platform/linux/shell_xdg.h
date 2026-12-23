#ifndef CURUK_SHELL_XDG_H
#define CURUK_SHELL_XDG_H

#include <stdbool.h>

/* Daemon side (Linux and BSD, X11 or Wayland). Tray and notifications need
   CURUK_WITH_GTK=1 (GDBus); without it these only log. */
void xdg_shell_start(void);
void xdg_shell_stop(void);
void xdg_shell_tray_show(bool show);
void xdg_shell_notify(const char *title, const char *body);
/* Syntax check for "mod+mod+key"; the backend binds it on reload. */
bool xdg_hotkey_valid(const char *keys);

#endif /* CURUK_SHELL_XDG_H */
