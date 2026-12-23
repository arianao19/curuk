#ifndef CURUK_HOTKEY_H
#define CURUK_HOTKEY_H

#include <stdbool.h>

enum { HOTKEY_CTRL = 1, HOTKEY_ALT = 2, HOTKEY_SHIFT = 4, HOTKEY_SUPER = 8 };
#define HOTKEY_F1 0x101 /* F1..F12 follow in order */

typedef struct {
    unsigned mods;
    int key; /* ASCII (letters lower case), a panel_key() code or HOTKEY_F1..; 0 if unknown */
    const char *name; /* the key as written, inside the parsed string */
} Hotkey;

/* "ctrl+alt+g". False on an unknown modifier or an empty part. An unknown key
   name still parses, with key 0: X11 knows more names, the others refuse it. */
bool hotkey_parse(const char *text, Hotkey *out);

#endif
