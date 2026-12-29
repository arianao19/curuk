#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "hotkey.h"
#include "curuk.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct { const char *name; int value; } Name;

static const Name mod_names[] = {
    { "ctrl", HOTKEY_CTRL }, { "control", HOTKEY_CTRL }, { "alt", HOTKEY_ALT },
    { "option", HOTKEY_ALT }, { "shift", HOTKEY_SHIFT }, { "super", HOTKEY_SUPER },
    { "win", HOTKEY_SUPER }, { "cmd", HOTKEY_SUPER }, { "command", HOTKEY_SUPER }, { NULL, 0 }
};

static const Name key_names[] = {
    { "space", ' ' }, { "return", '\r' }, { "enter", '\r' }, { "escape", 27 }, { "tab", '\t' },
    { "delete", 127 }, { "backspace", 127 }, { "up", 0x81 }, { "down", 0x82 },
    { "left", 0x83 }, { "right", 0x84 }, { NULL, 0 }
};

static int
lookup(const Name *names, const char *text, size_t n)
{
    for (; names->name; names++)
        if (strlen(names->name) == n && strncasecmp(names->name, text, n) == 0)
            return names->value;
    return 0;
}

bool
hotkey_parse(const char *text, Hotkey *out)
{
    if (!text || strlen(text) >= KEY_MAX)
        return false;
    unsigned mods = 0;
    const char *plus;
    while ((plus = strchr(text, '+')) != NULL) {
        int mod = lookup(mod_names, text, (size_t)(plus - text));
        if (!mod)
            return false;
        mods |= (unsigned)mod;
        text = plus + 1;
    }
    if (!*text)
        return false;
    int key = lookup(key_names, text, strlen(text));
    if (!text[1] && *text > ' ' && *text < 127)
        key = tolower((unsigned char)*text);
    if ((*text == 'f' || *text == 'F') && text[1] >= '1' && text[1] <= '9') {
        char *end;
        long n = strtol(text + 1, &end, 10);
        if (!*end && n <= 12)
            key = HOTKEY_F1 + (int)n - 1;
    }
    *out = (Hotkey){ mods, key, text };
    return true;
}
