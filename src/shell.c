#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "shell.h"
#include "config.h"
#include "ipc.h"
#include "log.h"

#include <ctype.h>
#include <stdlib.h>

#include <stdio.h>
#include <string.h>

const char *g_config_path;
bool g_no_tray;

void
curuk_notify(const char *title, const char *body)
{
    LOG_WARN("%s: %s", title, body);
    if (g_cfg.notify && g_ops && g_ops->notify)
        g_ops->notify(title, body);
}

bool
curuk_tray_wanted(void)
{
    return g_cfg.tray && !g_no_tray;
}

bool
curuk_reload(void)
{
    Config next;
    config_defaults(&next);
    if (g_config_path) {
        FILE *f = fopen(g_config_path, "r");
        if (f) {
            fclose(f);
            if (!config_load(&next, g_config_path)) {
                curuk_notify("Curuk settings not applied",
                             "The config file has errors; the current settings stay active.");
                return false;
            }
        }
    }
    char body[160] = "";
    if (strcmp(next.kb_open, g_cfg.kb_open) != 0 && g_ops && g_ops->rebind &&
        !g_ops->rebind(next.kb_open)) {
        bool restored = g_ops->rebind(g_cfg.kb_open);
        snprintf(body, sizeof body, "Hotkey \"%s\" is taken or invalid; %s%s%s.", next.kb_open,
                 restored ? "keeping \"" : "use `curuk panel`", restored ? g_cfg.kb_open : "",
                 restored ? "\"" : "");
        if (restored)
            memcpy(next.kb_open, g_cfg.kb_open, sizeof next.kb_open);
        else
            next.kb_open[0] = '\0';
    }
    bool tray_was = curuk_tray_wanted();
    g_cfg = next;
    if (g_ops && g_ops->tray_show && curuk_tray_wanted() != tray_was)
        g_ops->tray_show(curuk_tray_wanted());
    if (body[0])
        curuk_notify("Curuk hotkey not changed", body);
    LOG_INFO("config reloaded%s%s", g_config_path ? " from " : "", g_config_path ? g_config_path : "");
    return true;
}

int
curuk_settings_text(const char *config_path)
{
    printf("Settings window is not available in this build.\n"
           "Edit %s (see example.toml), then run `curuk reload`.\n",
           config_path ? config_path : "the config file");
    return config_path ? 0 : 1;
}

/* Copy src without leading/trailing blanks; false when it does not fit. */
static bool
trimmed(const char *src, size_t n, char *dst, size_t size)
{
    while (n && isspace((unsigned char)*src)) { src++; n--; }
    while (n && isspace((unsigned char)src[n - 1])) n--;
    if (n >= size)
        return false;
    memcpy(dst, src, n);
    dst[n] = '\0';
    return true;
}

SettingsResult
settings_save(const char *path, const Config *was, const SettingsForm *form,
              bool (*hotkey_valid)(const char *keys))
{
    char hotkey[KEY_MAX], step_text[16], q[2 * CURUK_APP_MAX + 3];
    if (!path || !was || !form)
        return SETTINGS_WRITE_FAILED;

    const char *hk = form->hotkey ? form->hotkey : "";
    if (!trimmed(hk, strlen(hk), hotkey, sizeof hotkey) ||
        (hotkey[0] && hotkey_valid && !hotkey_valid(hotkey)))
        return SETTINGS_BAD_HOTKEY;

    const char *st = form->scroll_step ? form->scroll_step : "";
    if (!trimmed(st, strlen(st), step_text, sizeof step_text))
        return SETTINGS_BAD_STEP;
    char *end = NULL;
    long step = strtol(step_text, &end, 10);
    if (!step_text[0] || *end || step < 1 || step > 64)
        return SETTINGS_BAD_STEP;

    /* The loader reads one line of at most 510 bytes; keep the key line well
       inside it. */
    char list[440] = "[";
    size_t used = 1;
    int count = 0;
    bool apps_changed = false;
    const char *p = form->apps ? form->apps : "";
    while (*p) {
        size_t n = strcspn(p, "\r\n");
        char name[CURUK_APP_MAX];
        if (!trimmed(p, n, name, sizeof name))
            return SETTINGS_BAD_APPS;
        p += n;
        p += strspn(p, "\r\n");
        if (!name[0])
            continue;
        if (count == CURUK_EXCLUDED_MAX || !config_quote(name, q, sizeof q) ||
            used + strlen(q) + 3 >= sizeof list)
            return SETTINGS_BAD_APPS;
        used += (size_t)snprintf(list + used, sizeof list - used, "%s%s", count ? ", " : "", q);
        apps_changed |= count >= was->excluded_count || strcmp(name, was->excluded_apps[count]) != 0;
        count++;
    }
    snprintf(list + used, sizeof list - used, "]");
    apps_changed |= count != was->excluded_count;

    bool ok = true;
    if (strcmp(hotkey, was->kb_open) != 0)
        ok = config_quote(hotkey, q, sizeof q) && config_set(path, "keybindings", "open", q);
    if (ok && step != was->scroll_step) {
        char num[8];
        snprintf(num, sizeof num, "%ld", step);
        ok = config_set(path, "general", "scroll_step", num);
    }
    if (ok && apps_changed)
        ok = config_set(path, "general", "excluded_apps", list);
    if (ok && form->tray != was->tray)
        ok = config_set(path, "general", "tray", form->tray ? "true" : "false");
    if (ok && form->notify != was->notify)
        ok = config_set(path, "general", "notify", form->notify ? "true" : "false");
    if (!ok)
        return SETTINGS_WRITE_FAILED;
    if (!ipc_peer_alive())
        return SETTINGS_SAVED;
    return ipc_send_command("reload") ? SETTINGS_APPLIED : SETTINGS_NOT_APPLIED;
}

const char *
settings_message(SettingsResult r)
{
    switch (r) {
    case SETTINGS_APPLIED: return "Saved and applied.";
    case SETTINGS_SAVED: return "Saved. Curuk is not running; it will use these settings when it starts.";
    case SETTINGS_NOT_APPLIED: return "Saved, but the running Curuk did not take the new settings.";
    case SETTINGS_BAD_HOTKEY: return "The hotkey is not valid. Use modifiers and a key, e.g. alt+;.";
    case SETTINGS_BAD_STEP: return "Scroll step must be a whole number from 1 to 64.";
    case SETTINGS_BAD_APPS: return "Excluded apps: at most 8 entries, each a short name without control characters.";
    case SETTINGS_WRITE_FAILED: return "Could not save the config file.";
    }
    return "";
}

void
settings_apps_text(const Config *cfg, char *out, size_t size)
{
    size_t used = 0;
    if (!size)
        return;
    out[0] = '\0';
    for (int i = 0; i < cfg->excluded_count && used < size; i++) {
        int n = snprintf(out + used, size - used, "%s%s", i ? "\n" : "", cfg->excluded_apps[i]);
        if (n < 0)
            break;
        used += (size_t)n;
    }
}
