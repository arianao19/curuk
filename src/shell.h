#ifndef SHELL_H
#define SHELL_H

#include "curuk.h"

/* Config file the daemon loaded or will create; NULL when none is known. */
extern const char *g_config_path;
/* Tray disabled from the command line (`--no-tray`), whatever the config says. */
extern bool g_no_tray;

/* Re-read g_config_path and apply it; a hotkey that cannot be bound keeps the
   old one. Returns false when nothing could be applied. */
bool curuk_reload(void);
/* Log, then show a desktop notification when enabled and available. */
void curuk_notify(const char *title, const char *body);
bool curuk_tray_wanted(void);
/* What a settings window collects, as typed. */
typedef struct {
    const char *hotkey;      /* "" turns the hotkey off */
    const char *scroll_step; /* decimal 1-64 */
    const char *apps;        /* one app per line */
    bool tray, notify;
} SettingsForm;

typedef enum {
    SETTINGS_APPLIED = 0,  /* saved and the running daemon reloaded */
    SETTINGS_SAVED,        /* saved; no daemon running, next start uses it */
    SETTINGS_NOT_APPLIED,  /* saved, but the daemon did not take it */
    SETTINGS_BAD_HOTKEY,
    SETTINGS_BAD_STEP,
    SETTINGS_BAD_APPS,
    SETTINGS_WRITE_FAILED,
} SettingsResult;

/* Validate, write only changed keys (comments elsewhere survive), then ask a
   running daemon to reload. hotkey_valid is the backend's parser. */
SettingsResult settings_save(const char *path, const Config *was, const SettingsForm *form,
                             bool (*hotkey_valid)(const char *keys));
const char *settings_message(SettingsResult r);
/* Excluded apps as the one-per-line text a form shows. */
void settings_apps_text(const Config *cfg, char *out, size_t size);

int curuk_settings_tui(const char *config_path);
/* `curuk settings` without a GUI: say where the file is and how to apply it. */
int curuk_settings_text(const char *config_path);

#endif
