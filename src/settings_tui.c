#if !defined(_WIN32) && !defined(__APPLE__)
#define _XOPEN_SOURCE 700
#endif
#ifdef __APPLE__
#include <ApplicationServices/ApplicationServices.h>
#endif
#include "config.h"
#include "log.h"
#include "shell.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { UP = 256, DOWN, LEFT, RIGHT, RESIZE, INPUT_END };
static int width, height;
enum Tone { NORMAL, HEADING, SELECTED };

#ifdef _WIN32
#include "../platform/windows/windows_shell.h"
#include <windows.h>
#include <io.h>
#define valid_hotkey windows_hotkey_valid

static HANDLE input, screen, original;
static DWORD input_mode;

static bool screen_start(void)
{
    input = GetStdHandle(STD_INPUT_HANDLE);
    original = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode;
    if (!GetConsoleMode(input, &input_mode) || !GetConsoleMode(original, &mode))
        return false;
    screen =
        CreateConsoleScreenBuffer(GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  NULL, CONSOLE_TEXTMODE_BUFFER, NULL);
    if (screen == INVALID_HANDLE_VALUE)
        return false;
    if (!SetConsoleActiveScreenBuffer(screen) ||
        !SetConsoleMode(input, ENABLE_WINDOW_INPUT | ENABLE_EXTENDED_FLAGS)) {
        SetConsoleActiveScreenBuffer(original);
        CloseHandle(screen);
        return false;
    }
    return true;
}

static void screen_end(void)
{
    SetConsoleMode(input, input_mode);
    SetConsoleActiveScreenBuffer(original);
    CloseHandle(screen);
}

static COORD origin;
static void screen_clear(void)
{
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (!GetConsoleScreenBufferInfo(screen, &info)) {
        width = height = 0;
        return;
    }
    origin = (COORD){info.srWindow.Left, info.srWindow.Top};
    width = info.srWindow.Right - origin.X + 1;
    height = info.srWindow.Bottom - origin.Y + 1;
    DWORD done;
    for (int i = 0; i < height; ++i) {
        FillConsoleOutputAttribute(screen, info.wAttributes, width, (COORD){origin.X, origin.Y + i},
                                   &done);
        FillConsoleOutputCharacterW(screen, L' ', width, (COORD){origin.X, origin.Y + i}, &done);
    }
}

static void divider(int y)
{
    DWORD done;
    FillConsoleOutputCharacterW(screen, L'\u2500', width, (COORD){origin.X, origin.Y + y}, &done);
}

static void tint(int y, int x, int cells, enum Tone tone)
{
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (!GetConsoleScreenBufferInfo(screen, &info))
        return;
    WORD attr = info.wAttributes;
    if (tone == SELECTED)
        attr = BACKGROUND_GREEN | BACKGROUND_BLUE | BACKGROUND_INTENSITY;
    else if (tone == HEADING)
        attr |= FOREGROUND_INTENSITY;
    DWORD done;
    FillConsoleOutputAttribute(screen, attr, cells, (COORD){origin.X + x, origin.Y + y}, &done);
}

static void paint(int y, int x, const char *s, int n)
{
    WCHAR buf[512];
    int len = MultiByteToWideChar(CP_UTF8, 0, s, n, buf, 512);
    DWORD done;
    WriteConsoleOutputCharacterW(screen, buf, len, (COORD){origin.X + x, origin.Y + y}, &done);
}

static void cursor(int y, int x, bool show)
{
    CONSOLE_CURSOR_INFO info = {25, show};
    SetConsoleCursorInfo(screen, &info);
    if (show)
        SetConsoleCursorPosition(screen, (COORD){origin.X + x, origin.Y + y});
}

static int read_key(void)
{
    static unsigned char bytes[4];
    static int index, count;
    static WCHAR high;
    if (index < count)
        return bytes[index++];
    for (;;) {
        INPUT_RECORD event;
        DWORD done;
        if (!ReadConsoleInputW(input, &event, 1, &done) || !done)
            return INPUT_END;
        if (event.EventType == WINDOW_BUFFER_SIZE_EVENT)
            return RESIZE;
        if (event.EventType != KEY_EVENT || !event.Event.KeyEvent.bKeyDown)
            continue;
        KEY_EVENT_RECORD key = event.Event.KeyEvent;
        switch (key.wVirtualKeyCode) {
        case VK_UP:
            return UP;
        case VK_DOWN:
            return DOWN;
        case VK_LEFT:
            return LEFT;
        case VK_RIGHT:
            return RIGHT;
        }
        WCHAR ch = key.uChar.UnicodeChar;
        if (!ch)
            continue;
        if (ch >= 0xd800 && ch <= 0xdbff) {
            high = ch;
            continue;
        }
        WCHAR pair[2] = {high, ch};
        int size = high ? 2 : 1;
        high = 0;
        count = WideCharToMultiByte(CP_UTF8, 0, pair + 2 - size, size, (char *)bytes, 4, NULL, NULL);
        index = 0;
        if (count)
            return bytes[index++];
    }
}
#else
#ifdef __APPLE__
#include "../platform/macos/macos_hotkey.h"
#define valid_hotkey macos_hotkey_valid
#else
#include "../platform/linux/shell_xdg.h"
#define valid_hotkey xdg_hotkey_valid
#endif
#undef KEY_MAX
#include <curses.h>
#include <locale.h>
#include <wchar.h>
#include <unistd.h>

static SCREEN *screen;
static bool accent;
static bool screen_start(void)
{
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
        return false;
    setlocale(LC_CTYPE, "");
    setenv("ESCDELAY", "25", 0); /* curses waits 1 s after Esc by default */
    screen = newterm(NULL, stdout, stdin);
    if (!screen)
        return false;
    accent = has_colors() && start_color() == OK && init_pair(1, COLOR_BLACK, COLOR_CYAN) == OK;
    raw();
    noecho();
    keypad(stdscr, TRUE);
    setenv("CURUK_LOG", "none", 1); /* stderr would write over the form */
    log_init();
    return true;
}

static void screen_end(void)
{
    endwin();
    delscreen(screen);
}
static void screen_clear(void)
{
    erase();
    getmaxyx(stdscr, height, width);
}
static void divider(int y) { mvhline(y, 0, ACS_HLINE, width); }

static void tint(int y, int x, int cells, enum Tone tone)
{
    attr_t attr = tone == SELECTED && !accent ? A_REVERSE : tone == NORMAL ? A_NORMAL : A_BOLD;
    mvchgat(y, x, cells, attr, tone == SELECTED && accent ? 1 : 0, NULL);
}

static void paint(int y, int x, const char *s, int n) { mvaddnstr(y, x, s, n); }
static void cursor(int y, int x, bool show)
{
    curs_set(show);
    if (show)
        move(y, x);
    refresh();
}

static int read_key(void)
{
    int key = getch();
    if (key == 27) { /* Alt+key and unknown sequences start with Esc too: drop them whole */
        bool more = false;
        nodelay(stdscr, TRUE);
        while (getch() != ERR)
            more = true;
        nodelay(stdscr, FALSE);
        if (more)
            return RESIZE;
    }
    switch (key) {
    case KEY_UP:
        return UP;
    case KEY_DOWN:
        return DOWN;
    case KEY_LEFT:
        return LEFT;
    case KEY_RIGHT:
        return RIGHT;
    case KEY_ENTER:
        return '\r';
    case KEY_BACKSPACE:
        return 8;
    case KEY_RESIZE:
        return RESIZE;
    case ERR:
        return INPUT_END;
    default:
        return key <= 255 ? key : RESIZE;
    }
}
#endif

static bool continuation(char c) { return ((unsigned char)c & 0xc0) == 0x80; }

static int cursor_columns(const char *s, int length)
{
#ifdef _WIN32
    WCHAR buffer[CURUK_APP_MAX];
    WORD types[CURUK_APP_MAX];
    int n = MultiByteToWideChar(CP_UTF8, 0, s, length, buffer, CURUK_APP_MAX);
    if (!GetStringTypeW(CT_CTYPE3, buffer, n, types))
        return length;
    int columns = 0;
    for (int i = 0; i < n; ++i)
        if (!(types[i] & C3_NONSPACING))
            columns += (types[i] & C3_FULLWIDTH) ? 2 : 1;
    return columns;
#else
    int columns = 0;
    mbstate_t state = {0};
    while (length > 0) {
        wchar_t wc;
        int n = (int)mbrtowc(&wc, s, (size_t)length, &state);
        if (n <= 0)
            return columns + length;
        int cells = wcwidth(wc);
        columns += cells < 0 ? 1 : cells;
        s += n;
        length -= n;
    }
    return columns;
#endif
}

static void label(int y, int x, const char *s)
{
    if (x >= width || y >= height)
        return;
    int n = (int)strlen(s);
    if (n > width - x) {
        n = width - x;
        while (n && continuation(s[n]))
            --n;
    }
    if (n)
        paint(y, x, s, n);
}

enum { HOTKEY, STEP, TRAY, NOTIFY, APPS, SAVE, CANCEL };
static const char *const names[] = {"Grid shortcut",      "Scroll step",   "Show tray icon",
                                    "Show notifications", "Excluded apps", "[ Save changes ]",
                                    "[ Cancel ]"};

typedef struct {
    Config original, draft;
    char step[16], edit[CURUK_APP_MAX];
    int field, app, pos;
    char input_bytes[4];
    int input_length, input_needed;
    bool list, editing, help, confirm;
    const char *message;
} Form;

static bool dirty(const Form *f)
{
    char step[16];
    snprintf(step, sizeof step, "%d", f->original.scroll_step);
    for (int i = 0; i < f->draft.excluded_count; ++i)
        if (strcmp(f->draft.excluded_apps[i], f->original.excluded_apps[i]))
            return true;
    return strcmp(step, f->step) || strcmp(f->draft.kb_open, f->original.kb_open) ||
           f->draft.tray != f->original.tray || f->draft.notify != f->original.notify ||
           f->draft.excluded_count != f->original.excluded_count;
}

static const char *value(const Form *f, int field)
{
    switch (field) {
    case HOTKEY:
        return f->draft.kb_open;
    case STEP:
        return f->step;
    case TRAY:
        return f->draft.tray ? "On" : "Off";
    case NOTIFY:
        return f->draft.notify ? "On" : "Off";
    case APPS:
        return "Edit list >";
    default:
        return "";
    }
}

static int list_end(const Form *f)
{
    return f->draft.excluded_count + (f->draft.excluded_count < CURUK_EXCLUDED_MAX);
}

static void draw(const Form *f)
{
    screen_clear();
    if (width < 16 || height < 5) {
        label(0, 0, f->confirm ? "^C: discard" : "Resize terminal");
        cursor(0, 0, false);
        return;
    }
    const char *title = f->list ? "Excluded apps" : width < 18 ? "Settings" : "CURUK / Settings";
    label(0, 0, title);
    tint(0, 0, width, HEADING);
    bool changed = dirty(f);
    if (f->editing) {
        const char *previous =
            f->list ? (f->app < f->draft.excluded_count ? f->draft.excluded_apps[f->app] : "")
                    : value(f, f->field);
        changed |= strcmp(f->edit, previous) != 0;
    }
    if (changed) {
        const char *badge = width >= 34 ? "Unsaved changes" : "*";
        label(0, width - (int)strlen(badge), badge);
    }
    if (f->confirm || f->help) {
        label(1, 0, f->confirm ? "Discard changes?" : "Arrows: navigate");
        label(2, 0, f->confirm ? "Y: discard" : "Enter: edit/done");
        label(3, 0, f->confirm ? "N: keep editing" : f->list ? "D: delete app" : "Space: toggle");
        if (f->help)
            label(4, 0, "Esc: back");
        cursor(0, 0, false);
        return;
    }
    int stride = !f->list && width < 42 ? 2 : 1;
    bool grouped = !f->list && height >= 11 + stride * 5;
    int top = grouped ? 3 : 1;
    int capacity = (height - 3) / stride;
    int focus = f->list ? f->app : f->field;
    int last = f->list ? list_end(f) : CANCEL;
    int first = !grouped && focus >= capacity ? focus - capacity + 1 : 0;
    int cy = 0, cx = 0;
    if (grouped) {
        divider(1);
        divider(height - 5);
        label(2, 1, "Keyboard & pointer");
        tint(2, 0, width, HEADING);
        int desktop = top + 2 * stride + 1;
        label(desktop, 1, "Desktop");
        tint(desktop, 0, width, HEADING);
    }
    for (int i = first; i <= last && (grouped || i - first < capacity); ++i) {
        int y = top + (i - first) * stride;
        if (grouped && i >= TRAY)
            y += 2;
        int row = y;
        int x = 2;
        const char *v;
        if (grouped && i >= SAVE) {
            int button = i == SAVE ? 1 : 20;
            if (width < 32)
                button = 1;
            y = height - 4 + (width < 32 && i == CANCEL);
            label(y, button, names[i]);
            if (i == focus)
                tint(y, button, (int)strlen(names[i]), SELECTED);
            continue;
        }
        if (i == focus)
            label(y, 0, ">");
        if (f->list) {
            v = i == last                      ? "[ Back ]"
                : i == f->draft.excluded_count ? "[ Add app ]"
                                               : f->draft.excluded_apps[i];
        } else {
            label(y, x, names[i]);
            v = value(f, i);
            if (stride == 2)
                ++y;
            else {
                int cells = cursor_columns(v, (int)strlen(v));
                x = f->editing && i == focus ? 22 : width - 2 - cells;
                if (x < 22)
                    x = 22;
            }
        }
        if (f->editing && i == focus) {
            int start = f->pos >= width - x ? f->pos - (width - x) + 1 : 0;
            while (start < f->pos && continuation(f->edit[start]))
                ++start;
            cy = y;
            cx = x + cursor_columns(f->edit + start, f->pos - start);
            v = f->edit + start;
        }
        label(y, x, v);
        if (i == focus) {
            tint(row, 0, width, SELECTED);
            if (row != y)
                tint(y, 0, width, SELECTED);
        }
    }
    static const char *const tips[] = {"Shortcut that opens the grid.",
                                       "Distance per scroll action. Choose 1-64.",
                                       "Show Curuk in the tray or menu bar.",
                                       "Show desktop notifications.",
                                       "Choose apps where the grid stays closed.",
                                       "Write changes to the configuration file.",
                                       "Exit the settings editor."};
    const char *tip = f->list ? "One application per entry." : tips[f->field];
    label(height - 2, 0, f->message ? f->message : tip);
    const char *hint = f->editing ? "Enter: done  Esc: undo"
                       : f->list  ? "Enter: edit  D: delete  Esc: back"
                                  : "Arrows: select  Enter: open  Space: toggle  ?: help";
    label(height - 1, 0, !f->editing && width < (int)strlen(hint) ? "? Help" : hint);
    cursor(cy, cx, f->editing);
}

static void edit_key(Form *f, int k)
{
    size_t len = strlen(f->edit);
    if (k == 27) {
        f->editing = false;
        return;
    }
    if (k == '\r' || k == '\n') { /* typing kept len below the field's size */
        if (f->list) {
            if (!len) {
                f->message = "Enter an app name.";
                return;
            }
            memcpy(f->draft.excluded_apps[f->app], f->edit, len + 1);
            if (f->app == f->draft.excluded_count)
                ++f->draft.excluded_count;
        } else if (f->field == HOTKEY)
            memcpy(f->draft.kb_open, f->edit, len + 1);
        else
            memcpy(f->step, f->edit, len + 1);
        f->editing = false;
        return;
    }
    if ((k == LEFT || k == 8 || k == 127) && f->pos) {
        int old = f->pos--;
        while (f->pos && continuation(f->edit[f->pos]))
            --f->pos;
        if (k != LEFT)
            memmove(f->edit + f->pos, f->edit + old, len - old + 1);
    } else if (k == RIGHT && f->pos < (int)len) {
        do {
            ++f->pos;
        } while (continuation(f->edit[f->pos]));
    } else if (k >= 32 && k < 256 && k != 127) {
        size_t cap = f->list              ? sizeof f->edit
                     : f->field == HOTKEY ? sizeof f->draft.kb_open
                                          : sizeof f->step;
        if (!continuation((char)k)) {
            f->input_length = 0;
            f->input_needed = k < 128                  ? 1
                              : k >= 0xc2 && k <= 0xdf ? 2
                              : k >= 0xe0 && k <= 0xef ? 3
                              : k >= 0xf0 && k <= 0xf4 ? 4
                                                       : 0;
        } else if (!f->input_length)
            return;
        if (!f->input_needed)
            return;
        f->input_bytes[f->input_length++] = (char)k;
        if (f->input_length < f->input_needed)
            return;
        size_t n = (size_t)f->input_length;
        f->input_length = 0;
        if (len + n >= cap) {
            f->message = "Field is full.";
            return;
        }
        memmove(f->edit + f->pos + n, f->edit + f->pos, len - f->pos + 1);
        memcpy(f->edit + f->pos, f->input_bytes, n);
        f->pos += (int)n;
    }
}

int curuk_settings_tui(const char *path)
{
    Form f = {0};
    config_defaults(&f.original);
    if (!path || (access(path, 0) == 0 ? !config_load(&f.original, path) : errno != ENOENT)) {
        fputs("Cannot read configuration.\n", stderr);
        return 1;
    }
    f.draft = f.original;
    snprintf(f.step, sizeof f.step, "%d", f.original.scroll_step);
    if (!screen_start()) {
        fputs("Settings require an interactive terminal.\n", stderr);
        return 1;
    }
    const char *result = NULL;
    for (;;) {
        draw(&f);
        int k = read_key();
        if (k == INPUT_END)
            break;
        if (k == RESIZE)
            continue;
        if (k == 3) {
            if (f.confirm || (!f.editing && !dirty(&f)))
                break;
            f.help = false;
            f.confirm = true; /* checked before f.editing, so N returns to the field */
            continue;
        }
        if (width < 16 || height < 5)
            continue;
        f.message = NULL;
        if (f.confirm) {
            if (k == 'y' || k == 'Y')
                break;
            if (k == 'n' || k == 'N' || k == 27)
                f.confirm = false;
            continue;
        }
        if (f.help) {
            f.help = false;
            continue;
        }
        if (f.editing) {
            edit_key(&f, k);
            continue;
        }
        int *focus = f.list ? &f.app : &f.field;
        int last = f.list ? list_end(&f) : CANCEL;
        bool enter = k == '\r' || k == '\n';
        if (k == UP && *focus > 0)
            --*focus;
        else if ((k == DOWN || k == '\t') && *focus < last)
            ++*focus;
        else if (k == '?')
            f.help = true;
        else if (f.list && (k == 27 || (enter && f.app == last)))
            f.list = false;
        else if (k == 27 || (!f.list && enter && f.field == CANCEL)) {
            if (!dirty(&f))
                break;
            f.confirm = true;
        } else if (f.list && (k == 'd' || k == 'D') && f.app < f.draft.excluded_count) {
            --f.draft.excluded_count;
            memmove(f.draft.excluded_apps[f.app], f.draft.excluded_apps + f.app + 1,
                    (f.draft.excluded_count - f.app) * sizeof f.edit);
        } else if (enter && (f.list || f.field <= STEP)) {
            const char *v = f.list
                                ? (f.app < f.draft.excluded_count ? f.draft.excluded_apps[f.app] : "")
                                : value(&f, f.field);
            snprintf(f.edit, sizeof f.edit, "%s", v);
            f.pos = (int)strlen(f.edit);
            f.input_length = 0;
            f.editing = true;
        } else if (!f.list && (enter || k == ' ')) {
            if (f.field == TRAY)
                f.draft.tray = !f.draft.tray;
            else if (f.field == NOTIFY)
                f.draft.notify = !f.draft.notify;
            else if (enter && f.field == APPS) {
                f.list = true;
                f.app = 0;
            } else if (enter && f.field == SAVE) {
                char apps[CURUK_EXCLUDED_MAX * (CURUK_APP_MAX + 1)];
                settings_apps_text(&f.draft, apps, sizeof apps);
                SettingsForm form = {f.draft.kb_open, f.step, apps, f.draft.tray, f.draft.notify};
                SettingsResult r = settings_save(path, &f.original, &form, valid_hotkey);
                if (r <= SETTINGS_NOT_APPLIED) {
                    result = settings_message(r);
                    break;
                }
                f.message = settings_message(r);
                if (r == SETTINGS_BAD_HOTKEY)
                    f.field = HOTKEY;
                if (r == SETTINGS_BAD_STEP)
                    f.field = STEP;
                if (r == SETTINGS_BAD_APPS)
                    f.field = APPS;
            }
        }
    }
    screen_end();
    if (result)
        puts(result);
    return 0;
}
