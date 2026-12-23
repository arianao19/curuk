#ifndef CURUK_MACOS_SHELL_H
#define CURUK_MACOS_SHELL_H

#include <stdbool.h>

/* Daemon side: menu bar item, reopen handling, Accessibility prompt. */
void macos_shell_start(bool input_ready);
void macos_shell_input_ready(void);
void macos_shell_tray_show(bool show);
void macos_shell_notify(const char *title, const char *body);
/* `curuk settings`: own process, own run loop. */
int macos_settings_run(const char *config_path);

#endif /* CURUK_MACOS_SHELL_H */
