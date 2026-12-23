#import <Carbon/Carbon.h>

#include "curuk.h"
#include "log.h"
#include "macos_hotkey.h"

#include <string.h>
#include <strings.h>

#define MAX_HOTKEYS 32

typedef struct {
    EventHotKeyRef  ref;
    void          (*cb)(void *);
    void           *ud;
    UInt32          id;
    UInt32          code, mods;
} HotkeyEntry;

static HotkeyEntry  s_hotkeys[MAX_HOTKEYS];
static int          s_hotkey_count = 0;
static EventHandlerRef s_hk_handler = NULL;
static UInt32          s_hk_next_id = 1;

static const struct {
    const char *name;
    UInt32 code;
} s_keycode_map[] = {
    {"a",0x00},{"b",0x0B},{"c",0x08},{"d",0x02},{"e",0x0E},
    {"f",0x03},{"g",0x05},{"h",0x04},{"i",0x22},{"j",0x26},
    {"k",0x28},{"l",0x25},{"m",0x2E},{"n",0x2D},{"o",0x1F},
    {"p",0x23},{"q",0x0C},{"r",0x0F},{"s",0x01},{"t",0x11},
    {"u",0x20},{"v",0x09},{"w",0x0D},{"x",0x07},{"y",0x10},
    {"z",0x06},{";",0x29},{".",0x2F},
    {"0",0x1D},{"1",0x12},{"2",0x13},{"3",0x14},{"4",0x15},
    {"5",0x17},{"6",0x16},{"7",0x1A},{"8",0x1C},{"9",0x19},
    {"return",0x24},{"escape",0x35},{"space",0x31},{"tab",0x30},
    {"delete",0x33},{"backspace",0x33},
    {"up",0x7E},{"down",0x7D},{"left",0x7B},{"right",0x7C},
    {"f1",0x7A},{"f2",0x78},{"f3",0x63},{"f4",0x76},
    {"f5",0x60},{"f6",0x61},{"f7",0x62},{"f8",0x64},
    {"f9",0x65},{"f10",0x6D},{"f11",0x67},{"f12",0x6F},
    {NULL, 0}
};

int
macos_keycode_ascii(unsigned code)
{
    for (int i = 0; s_keycode_map[i].name; i++)
        if (s_keycode_map[i].code == code && !s_keycode_map[i].name[1])
            return s_keycode_map[i].name[0];
    return 0;
}

bool
macos_hotkey_is_registered(unsigned code, CGEventFlags flags)
{
    UInt32 mods = (flags & kCGEventFlagMaskCommand ? cmdKey : 0) |
        (flags & kCGEventFlagMaskShift ? shiftKey : 0) |
        (flags & kCGEventFlagMaskAlternate ? optionKey : 0) |
        (flags & kCGEventFlagMaskControl ? controlKey : 0);
    for (int i = 0; i < s_hotkey_count; i++)
        if (s_hotkeys[i].code == code && s_hotkeys[i].mods == mods)
            return true;
    return false;
}

/* What the current layout prints on a key, unshifted. */
static bool
keycode_label(UInt32 code, char out[CURUK_LABEL_MAX])
{
    TISInputSourceRef source = TISCopyCurrentKeyboardLayoutInputSource();
    if (!source)
        return false;
    CFDataRef data = TISGetInputSourceProperty(source, kTISPropertyUnicodeKeyLayoutData);
    UniChar text[4];
    UniCharCount n = 0;
    UInt32 dead = 0;
    bool ok = data && UCKeyTranslate((const UCKeyboardLayout *)CFDataGetBytePtr(data),
        (UInt16)code, kUCKeyActionDisplay, 0, LMGetKbdType(), kUCKeyTranslateNoDeadKeysMask,
        &dead, 4, &n, text) == noErr && n > 0 && text[0] > ' ';
    CFRelease(source);
    if (!ok)
        return false;
    CFStringRef string = CFStringCreateWithCharacters(NULL, text, n);
    ok = string && CFStringGetCString(string, out, CURUK_LABEL_MAX, kCFStringEncodingUTF8);
    if (string)
        CFRelease(string);
    return ok;
}

bool
macos_key_label(char us, char out[CURUK_LABEL_MAX])
{
    for (int i = 0; s_keycode_map[i].name; i++)
        if (s_keycode_map[i].name[0] == us && !s_keycode_map[i].name[1])
            return keycode_label(s_keycode_map[i].code, out);
    return false;
}

static bool
parse_hotkey(const char *keys, UInt32 *out_mods, UInt32 *out_keycode)
{
    if (!keys || !keys[0] || !out_mods || !out_keycode)
        return false;

    UInt32 mods = 0;
    const char *last_plus = strrchr(keys, '+');
    const char *key_part  = last_plus ? last_plus + 1 : keys;
    if (!*key_part)
        return false;

    const char *p = keys;
    while (p < key_part) {
        const char *end = strchr(p, '+');
        if (!end || end >= key_part)
            break;

        size_t tlen = (size_t)(end - p);
        char tok[KEY_MAX];
        if (tlen >= sizeof tok)
            tlen = sizeof(tok) - 1;
        memcpy(tok, p, tlen);
        tok[tlen] = '\0';

        if (strcasecmp(tok, "cmd") == 0 || strcasecmp(tok, "command") == 0)
            mods |= cmdKey;
        else if (strcasecmp(tok, "ctrl") == 0 || strcasecmp(tok, "control") == 0)
            mods |= controlKey;
        else if (strcasecmp(tok, "alt") == 0 || strcasecmp(tok, "option") == 0)
            mods |= optionKey;
        else if (strcasecmp(tok, "shift") == 0)
            mods |= shiftKey;

        p = end + 1;
    }

    /* The key that prints the character, else the key at its US position. */
    for (int i = 0; !key_part[1] && s_keycode_map[i].name; i++) {
        char label[CURUK_LABEL_MAX];
        if (!s_keycode_map[i].name[1] && keycode_label(s_keycode_map[i].code, label) &&
            strcasecmp(label, key_part) == 0) {
            *out_mods = mods;
            *out_keycode = s_keycode_map[i].code;
            return true;
        }
    }
    for (int i = 0; s_keycode_map[i].name; i++) {
        if (strcasecmp(s_keycode_map[i].name, key_part) == 0) {
            *out_mods = mods;
            *out_keycode = s_keycode_map[i].code;
            return true;
        }
    }

    LOG_ERR("unknown key name: '%s'", key_part);
    return false;
}

static OSStatus
hotkey_handler(EventHandlerCallRef next, EventRef event, void *data)
{
    (void)next;
    (void)data;

    EventHotKeyID hkid;
    GetEventParameter(event, kEventParamDirectObject,
                      typeEventHotKeyID, NULL, sizeof hkid, NULL, &hkid);

    for (int i = 0; i < s_hotkey_count; i++) {
        if (s_hotkeys[i].id == hkid.id) {
            s_hotkeys[i].cb(s_hotkeys[i].ud);
            return noErr;
        }
    }
    return eventNotHandledErr;
}

bool
macos_hotkey_register_impl(const char *keys, void (*cb)(void *), void *ud)
{
    if (!keys || !keys[0])
        return false;
    if (s_hotkey_count >= MAX_HOTKEYS) {
        LOG_ERR("hotkey limit reached");
        return false;
    }

    UInt32 mods = 0, keycode = 0;
    if (!parse_hotkey(keys, &mods, &keycode))
        return false;

    if (!s_hk_handler) {
        EventTypeSpec spec = { kEventClassKeyboard, kEventHotKeyPressed };
        InstallApplicationEventHandler(hotkey_handler, 1, &spec,
                                       NULL, &s_hk_handler);
    }

    UInt32 hid = s_hk_next_id++;
    EventHotKeyID hkid = { 'CRUK', hid };
    EventHotKeyRef ref = NULL;

    if (RegisterEventHotKey(keycode, mods, hkid,
                            GetApplicationEventTarget(), 0, &ref) != noErr) {
        LOG_ERR("failed to register hotkey: %s", keys);
        return false;
    }

    s_hotkeys[s_hotkey_count++] = (HotkeyEntry){
        .ref = ref, .cb = cb, .ud = ud, .id = hid, .code = keycode, .mods = mods
    };

    LOG_DEBUG("hotkey registered: %s (code=%u mods=%u)", keys, keycode, mods);
    return true;
}

void
macos_hotkey_unregister_all_impl(void)
{
    for (int i = 0; i < s_hotkey_count; i++)
        UnregisterEventHotKey(s_hotkeys[i].ref);
    s_hotkey_count = 0;
    if (s_hk_handler) {
        RemoveEventHandler(s_hk_handler);
        s_hk_handler = NULL;
    }
}

bool
macos_hotkey_valid(const char *keys)
{
    UInt32 mods = 0, keycode = 0;
    return keys && keys[0] && parse_hotkey(keys, &mods, &keycode);
}
