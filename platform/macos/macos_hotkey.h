#ifndef CURUK_MACOS_HOTKEY_H
#define CURUK_MACOS_HOTKEY_H

#include <stdbool.h>

bool macos_hotkey_register_impl(const char *keys, void (*cb)(void *), void *ud);
void macos_hotkey_unregister_all_impl(void);
/* Binding the parser accepts (registration may still fail if taken). */
bool macos_hotkey_valid(const char *keys);
/* Physical key as an ANSI-layout character; 0 if it is not a character key. */
int macos_keycode_ascii(unsigned code);

#endif /* CURUK_MACOS_HOTKEY_H */
