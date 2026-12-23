#ifndef CURUK_WINDOWS_SHELL_H
#define CURUK_WINDOWS_SHELL_H

#include <stdbool.h>

/* Daemon side: notification-area icon, balloon notifications. */
bool win_shell_start(void);
void win_shell_stop(void);
void win_shell_tray_show(bool show);
void win_shell_notify(const char *title, const char *body);
/* `curuk settings`, `curuk install`, `curuk uninstall`. */
int win_settings_run(const char *config_path);
int win_install(bool install, const char *config_path);
/* windows.c: hotkey parser used by the settings window. */
bool windows_hotkey_valid(const char *keys);

#endif /* CURUK_WINDOWS_SHELL_H */
