#ifndef CONFIG_H
#define CONFIG_H

#include "curuk.h"

void config_defaults(Config *cfg);
bool config_exists(const char *path);
bool config_load(Config *cfg, const char *path);
const char *config_default_path(void);
bool config_is_excluded_app(const Config *cfg, const char *app_name);
/* TOML basic string for src, or false when it does not fit or has a control
   character the loader cannot read back. */
bool config_quote(const char *src, char *dst, size_t dstsz);
/* Set section.key to a TOML literal in place, keeping every other line, and
   replace the file atomically; creates the file and its directory if needed. */
bool config_set(const char *path, const char *section, const char *key, const char *value);

#endif
