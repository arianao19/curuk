/*
 * windows_shell.c - notification-area icon, balloon notifications, settings
 * window, start-at-login and Start Menu shortcut.
 *
 * Wide-character APIs throughout so app names round-trip as UTF-8. Newer
 * APIs (per-monitor DPI, LoadIconMetric) are looked up at run time; the
 * same binary runs on Windows XP and Windows 11.
 */
#define COBJMACROS
#include "config.h"
#include "curuk.h"
#include "ipc.h"
#include "log.h"
#include "panel.h"
#include "shell.h"
#include "windows_shell.h"

#include <windows.h>
#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define TRAY_MSG      (WM_APP + 2)
#define OPEN_GRID_MSG (WM_APP + 3)
#define TIMER_BALLOON 1
#define RUN_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define RUN_VALUE L"Curuk"
#define SETTINGS_CLASS L"Curuk.Settings"
#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0 /* Windows 8.1+; the XP-targeted headers omit it */
#endif

/* ── strings and paths ─────────────────────────────────────────────────── */

static wchar_t *
wide(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s ? s : "", -1, NULL, 0);
    wchar_t *w = n > 0 ? malloc((size_t)n * sizeof *w) : NULL;
    if (w && !MultiByteToWideChar(CP_UTF8, 0, s ? s : "", -1, w, n))
        w[0] = 0;
    return w;
}

static char *
utf8(const wchar_t *w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = n > 0 ? malloc((size_t)n) : NULL;
    if (s && !WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL))
        s[0] = 0;
    return s;
}

static char *
window_text(HWND control)
{
    int n = GetWindowTextLengthW(control);
    wchar_t *w = calloc((size_t)n + 1, sizeof *w);
    if (!w)
        return NULL;
    GetWindowTextW(control, w, n + 1);
    char *s = utf8(w);
    free(w);
    return s;
}

static void
set_text(HWND control, const char *s)
{
    wchar_t *w = wide(s);
    SetWindowTextW(control, w ? w : L"");
    free(w);
}

/* curukw.exe next to us (no console window), else this executable. */
static void
gui_exe(wchar_t *out, DWORD size)
{
    DWORD n = GetModuleFileNameW(NULL, out, size);
    if (!n || n >= size)
        return;
    wchar_t *slash = wcsrchr(out, L'\\');
    if (!slash || (size_t)(slash - out) + 12 >= size)
        return;
    wchar_t candidate[MAX_PATH];
    wcsncpy(candidate, out, (size_t)(slash - out) + 1);
    candidate[slash - out + 1] = 0;
    wcscat(candidate, L"curukw.exe");
    if (GetFileAttributesW(candidate) != INVALID_FILE_ATTRIBUTES)
        wcscpy(out, candidate);
}

/* `"exe" [-c "config"] [command]`; the config is only passed when it is not
   the default, so a moved %APPDATA% keeps working. */
static void
command_line(wchar_t *out, size_t size, const char *config_path, const wchar_t *command)
{
    wchar_t exe[MAX_PATH] = L"";
    gui_exe(exe, MAX_PATH);
    _snwprintf(out, size, L"\"%ls\"", exe);
    const char *def = config_default_path();
    if (config_path && (!def || strcmp(config_path, def) != 0)) {
        wchar_t *c = wide(config_path);
        size_t used = wcslen(out);
        _snwprintf(out + used, size - used, L" -c \"%ls\"", c ? c : L"");
        free(c);
    }
    if (command) {
        size_t used = wcslen(out);
        _snwprintf(out + used, size - used, L" %ls", command);
    }
    out[size - 1] = 0;
}

static bool
spawn(const char *config_path, const wchar_t *command)
{
    wchar_t cmd[2 * MAX_PATH + 64];
    command_line(cmd, sizeof cmd / sizeof *cmd, config_path, command);
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        LOG_ERR("cannot start %ls (%lu)", cmd, (unsigned long)GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

static void
open_config_file(const char *config_path)
{
    if (!config_path)
        return;
    if (GetFileAttributesA(config_path) == INVALID_FILE_ATTRIBUTES) {
        Config d;
        config_defaults(&d);
        char q[KEY_MAX * 2 + 3];
        if (!config_quote(d.kb_open, q, sizeof q) ||
            !config_set(config_path, "keybindings", "open", q))
            return;
    }
    wchar_t *p = wide(config_path);
    if (!p)
        return;
    /* .toml often has no handler: fall back to Notepad. */
    if ((INT_PTR)ShellExecuteW(NULL, L"open", p, NULL, NULL, SW_SHOWNORMAL) <= 32)
        ShellExecuteW(NULL, L"open", L"notepad.exe", p, NULL, SW_SHOWNORMAL);
    free(p);
}

/* ── start at login (HKCU Run) ─────────────────────────────────────────── */

static bool
login_enabled(void)
{
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return false;
    LONG r = RegQueryValueExW(key, RUN_VALUE, NULL, NULL, NULL, NULL);
    RegCloseKey(key);
    return r == ERROR_SUCCESS;
}

static bool
login_set(bool on, const char *config_path)
{
    HKEY key;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL) !=
        ERROR_SUCCESS)
        return false;
    LONG r;
    if (on) {
        wchar_t cmd[2 * MAX_PATH + 64];
        command_line(cmd, sizeof cmd / sizeof *cmd, config_path, NULL);
        r = RegSetValueExW(key, RUN_VALUE, 0, REG_SZ, (const BYTE *)cmd,
                           (DWORD)((wcslen(cmd) + 1) * sizeof *cmd));
    } else {
        r = RegDeleteValueW(key, RUN_VALUE);
        if (r == ERROR_FILE_NOT_FOUND)
            r = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    return r == ERROR_SUCCESS;
}

/* ── Start Menu shortcut ───────────────────────────────────────────────── */

static bool
shortcut_path(wchar_t *out)
{
    if (FAILED(SHGetFolderPathW(NULL, CSIDL_PROGRAMS, NULL, SHGFP_TYPE_CURRENT, out)) ||
        wcslen(out) + 12 >= MAX_PATH)
        return false;
    wcscat(out, L"\\Curuk.lnk");
    return true;
}

int
win_install(bool install, const char *config_path)
{
    wchar_t link[MAX_PATH], exe[MAX_PATH] = L"";
    if (!shortcut_path(link)) {
        fprintf(stderr, "curuk: cannot find the Start Menu folder\n");
        return 1;
    }
    if (!install) {
        bool ok = (DeleteFileW(link) || GetLastError() == ERROR_FILE_NOT_FOUND) &&
                  login_set(false, config_path);
        printf(ok ? "Removed the Start Menu shortcut and the sign-in entry.\n"
                  : "Could not remove the Start Menu shortcut or the sign-in entry.\n");
        return ok ? 0 : 1;
    }
    gui_exe(exe, MAX_PATH);
    HRESULT co = CoInitialize(NULL);
    IShellLinkW *sl = NULL;
    IPersistFile *pf = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW,
                                  (void **)&sl);
    if (SUCCEEDED(hr)) {
        IShellLinkW_SetPath(sl, exe);
        IShellLinkW_SetDescription(sl, L"Keyboard-driven mouse grid");
        IShellLinkW_SetIconLocation(sl, exe, 0);
        wchar_t dir[MAX_PATH];
        wcscpy(dir, exe);
        wchar_t *slash = wcsrchr(dir, L'\\');
        if (slash) {
            *slash = 0;
            IShellLinkW_SetWorkingDirectory(sl, dir);
        }
        hr = IShellLinkW_QueryInterface(sl, &IID_IPersistFile, (void **)&pf);
    }
    if (SUCCEEDED(hr))
        hr = IPersistFile_Save(pf, link, TRUE);
    if (pf)
        IPersistFile_Release(pf);
    if (sl)
        IShellLinkW_Release(sl);
    if (SUCCEEDED(co))
        CoUninitialize();
    if (FAILED(hr)) {
        fprintf(stderr, "curuk: cannot create the Start Menu shortcut (0x%08lx)\n", (unsigned long)hr);
        return 1;
    }
    printf("Added Curuk to the Start Menu. Settings: `curuk settings`; start at sign-in is in Settings.\n");
    return 0;
}

/* ── notification-area icon ────────────────────────────────────────────── */

static HWND tray_window;
static NOTIFYICONDATAW nid;
static bool tray_on, tray_temporary;
static UINT taskbar_created;
static HWINEVENTHOOK foreground_hook;
static HWND last_foreground;

static HICON
small_icon(void)
{
    HINSTANCE inst = GetModuleHandleW(NULL);
    typedef HRESULT(WINAPI * LoadIconMetricFn)(HINSTANCE, PCWSTR, int, HICON *);
    HMODULE cc = GetModuleHandleW(L"comctl32.dll");
    LoadIconMetricFn lim = cc ? (LoadIconMetricFn)(void (*)(void))GetProcAddress(cc, "LoadIconMetric") : NULL;
    HICON icon = NULL;
    if (lim && SUCCEEDED(lim(inst, MAKEINTRESOURCEW(1), 0 /* LIM_SMALL */, &icon)))
        return icon;
    return (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                             GetSystemMetrics(SM_CYSMICON), 0);
}

static bool
tray_add(void)
{
    memset(&nid, 0, sizeof nid);
    /* V2 size: the largest layout Windows XP accepts, balloons included. */
    nid.cbSize = NOTIFYICONDATAW_V2_SIZE;
    nid.hWnd = tray_window;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = TRAY_MSG;
    nid.hIcon = small_icon();
    wcscpy(nid.szTip, L"Curuk");
    return Shell_NotifyIconW(NIM_ADD, &nid) != 0;
}

static void
tray_remove(void)
{
    Shell_NotifyIconW(NIM_DELETE, &nid);
    if (nid.hIcon)
        DestroyIcon(nid.hIcon);
    nid.hIcon = NULL;
}

void
win_shell_tray_show(bool show)
{
    if (!tray_window || show == tray_on)
        return;
    if (show) {
        if (tray_temporary) {
            KillTimer(tray_window, TIMER_BALLOON);
            tray_temporary = false;
            tray_on = true;
            return;
        }
        tray_on = tray_add();
        if (!tray_on)
            LOG_WARN("notification-area icon not added (%lu)", (unsigned long)GetLastError());
    } else {
        tray_remove();
        tray_on = false;
    }
}

void
win_shell_notify(const char *title, const char *body)
{
    if (!tray_window)
        return;
    if (!tray_on && !tray_temporary) {
        /* Balloons need an icon: show one just for the message. */
        if (!tray_add())
            return;
        tray_temporary = true;
    }
    if (tray_temporary)
        SetTimer(tray_window, TIMER_BALLOON, 15000, NULL);
    wchar_t *t = wide(title), *b = wide(body);
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_WARNING;
    nid.uTimeout = 10000;
    _snwprintf(nid.szInfoTitle, sizeof nid.szInfoTitle / sizeof *nid.szInfoTitle, L"%ls", t ? t : L"");
    _snwprintf(nid.szInfo, sizeof nid.szInfo / sizeof *nid.szInfo, L"%ls", b ? b : L"");
    nid.szInfoTitle[sizeof nid.szInfoTitle / sizeof *nid.szInfoTitle - 1] = 0;
    nid.szInfo[sizeof nid.szInfo / sizeof *nid.szInfo - 1] = 0;
    if (!Shell_NotifyIconW(NIM_MODIFY, &nid))
        LOG_WARN("notification not shown (%lu)", (unsigned long)GetLastError());
    free(t);
    free(b);
}

/* Clicking the icon makes the taskbar the foreground window. Remember the
   last real window so "Open Grid" aims at the app the user was in. */
static void CALLBACK
on_foreground(HWINEVENTHOOK hook, DWORD event, HWND window, LONG object, LONG child, DWORD thread, DWORD time)
{
    (void)hook; (void)event; (void)object; (void)child; (void)thread; (void)time;
    wchar_t cls[64];
    if (!window || !GetClassNameW(window, cls, 64))
        return;
    static const wchar_t *const shell[] = {
        L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"NotifyIconOverflowWindow",
        L"TopLevelWindowForOverflowXamlIsland", L"#32768", L"Curuk.Tray",
    };
    for (size_t i = 0; i < sizeof shell / sizeof *shell; i++)
        if (wcscmp(cls, shell[i]) == 0)
            return;
    last_foreground = window;
}

enum { CMD_OPEN = 1, CMD_SETTINGS, CMD_CONFIG, CMD_QUIT };

static void
tray_menu(void)
{
    HMENU m = CreatePopupMenu();
    if (!m)
        return;
    wchar_t line[96];
    _snwprintf(line, 96, L"Curuk %hs", CURUK_VERSION);
    line[95] = 0;
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, line);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    wchar_t *hk = wide(g_cfg.kb_open);
    if (hk && hk[0])
        _snwprintf(line, 96, L"Open &Grid\t%ls", hk);
    else
        _snwprintf(line, 96, L"Open &Grid");
    line[95] = 0;
    free(hk);
    AppendMenuW(m, MF_STRING, CMD_OPEN, line);
    AppendMenuW(m, MF_STRING, CMD_SETTINGS, L"&Settings...");
    AppendMenuW(m, MF_STRING, CMD_CONFIG, L"Open &Config File");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, CMD_QUIT, L"&Quit Curuk");
    SetMenuDefaultItem(m, CMD_SETTINGS, FALSE);
    POINT pt;
    GetCursorPos(&pt);
    /* KB135788: the owner must be foreground and get a message afterwards,
       or the menu does not close when the user clicks elsewhere. */
    SetForegroundWindow(tray_window);
    UINT cmd = (UINT)TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, pt.x, pt.y, 0,
                                    tray_window, NULL);
    PostMessageW(tray_window, WM_NULL, 0, 0);
    DestroyMenu(m);
    switch (cmd) {
    case CMD_OPEN:
        if (last_foreground && IsWindow(last_foreground))
            SetForegroundWindow(last_foreground);
        PostMessageW(tray_window, OPEN_GRID_MSG, 0, 0);
        break;
    case CMD_SETTINGS: spawn(g_config_path, L"settings"); break;
    case CMD_CONFIG: open_config_file(g_config_path); break;
    case CMD_QUIT: if (g_ops) g_ops->quit(); break;
    default: break;
    }
}

static LRESULT CALLBACK
tray_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == TRAY_MSG) {
        UINT event = LOWORD(lparam);
        if (event == WM_RBUTTONUP || event == WM_LBUTTONUP || event == WM_CONTEXTMENU)
            tray_menu();
        else if (event == WM_LBUTTONDBLCLK)
            spawn(g_config_path, L"settings");
        return 0;
    }
    if (message == OPEN_GRID_MSG) {
        panel_open();
        return 0;
    }
    if (message == WM_TIMER && wparam == TIMER_BALLOON) {
        KillTimer(window, TIMER_BALLOON);
        if (tray_temporary) {
            tray_remove();
            tray_temporary = false;
        }
        return 0;
    }
    if (taskbar_created && message == taskbar_created) {
        /* Explorer restarted: the old icon is gone. */
        if (tray_on || tray_temporary)
            tray_add();
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

bool
win_shell_start(void)
{
    HINSTANCE inst = GetModuleHandleW(NULL);
    WNDCLASSW cls = { .lpfnWndProc = tray_proc, .hInstance = inst, .lpszClassName = L"Curuk.Tray" };
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        LOG_ERR("cannot register the tray window class (%lu)", (unsigned long)GetLastError());
        return false;
    }
    /* A hidden top-level window: message-only windows miss TaskbarCreated. */
    tray_window = CreateWindowExW(WS_EX_TOOLWINDOW, L"Curuk.Tray", L"Curuk", WS_POPUP, 0, 0, 0, 0,
                                  NULL, NULL, inst, NULL);
    if (!tray_window) {
        LOG_ERR("cannot create the tray window (%lu)", (unsigned long)GetLastError());
        return false;
    }
    taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    last_foreground = GetForegroundWindow();
    foreground_hook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, NULL,
                                      on_foreground, 0, 0,
                                      WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    if (curuk_tray_wanted())
        win_shell_tray_show(true);
    return true;
}

void
win_shell_stop(void)
{
    if (tray_on || tray_temporary)
        tray_remove();
    tray_on = tray_temporary = false;
    if (foreground_hook)
        UnhookWinEvent(foreground_hook);
    foreground_hook = NULL;
    if (tray_window)
        DestroyWindow(tray_window);
    tray_window = NULL;
}

/* ── settings window ───────────────────────────────────────────────────── */

enum {
    ID_HOTKEY = 100, ID_STEP, ID_SPIN, ID_APPS, ID_TRAY, ID_NOTIFY, ID_LOGIN, ID_STATUS, ID_OPENFILE,
    ID_LABEL0 = 200,
};

/* Layout at 96 DPI: x, y, w, h, class, text, style, id. */
typedef struct {
    int x, y, w, h;
    const wchar_t *cls, *text;
    DWORD style;
    int id;
    bool hint;
} Ctl;

static const Ctl CTLS[] = {
    { 12, 19, 124, 20, L"STATIC", L"Open &hotkey:", SS_RIGHT, ID_LABEL0, false },
    { 144, 16, 220, 23, L"EDIT", L"", WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL, ID_HOTKEY, false },
    { 144, 42, 300, 18, L"STATIC", L"e.g. alt+; or win+shift+g; empty = off", 0, ID_LABEL0 + 1, true },
    { 12, 73, 124, 20, L"STATIC", L"&Scroll step:", SS_RIGHT, ID_LABEL0 + 2, false },
    { 144, 70, 56, 23, L"EDIT", L"", WS_TABSTOP | WS_BORDER | ES_NUMBER, ID_STEP, false },
    { 0, 0, 0, 0, UPDOWN_CLASSW, L"", UDS_SETBUDDYINT | UDS_ALIGNRIGHT | UDS_ARROWKEYS | UDS_NOTHOUSANDS,
      ID_SPIN, false },
    { 210, 74, 234, 18, L"STATIC", L"Lines per Shift+h/j/k/l (1-64).", 0, ID_LABEL0 + 3, true },
    { 12, 107, 124, 20, L"STATIC", L"E&xcluded apps:", SS_RIGHT, ID_LABEL0 + 4, false },
    { 144, 104, 300, 84, L"EDIT", L"",
      WS_TABSTOP | WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN, ID_APPS, false },
    { 144, 192, 300, 18, L"STATIC", L"Program name (notepad.exe) or full path, one per line.", 0,
      ID_LABEL0 + 5, true },
    { 144, 220, 300, 20, L"BUTTON", L"Show icon in the &notification area",
      WS_TABSTOP | BS_AUTOCHECKBOX, ID_TRAY, false },
    { 144, 244, 300, 20, L"BUTTON", L"Show notifica&tions", WS_TABSTOP | BS_AUTOCHECKBOX, ID_NOTIFY, false },
    { 144, 268, 300, 20, L"BUTTON", L"Start Curuk when I sign &in", WS_TABSTOP | BS_AUTOCHECKBOX, ID_LOGIN,
      false },
    { 12, 298, 432, 32, L"STATIC", L"", 0, ID_STATUS, false },
    { 12, 338, 132, 28, L"BUTTON", L"Open &Config File", WS_TABSTOP | BS_PUSHBUTTON, ID_OPENFILE, false },
    { 270, 338, 84, 28, L"BUTTON", L"Save", WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK, false },
    { 360, 338, 84, 28, L"BUTTON", L"Cancel", WS_TABSTOP | BS_PUSHBUTTON, IDCANCEL, false },
};
enum { CLIENT_W = 456, CLIENT_H = 378 };

typedef struct {
    HWND window;
    const char *path;
    Config cfg;
    bool login_was;
    UINT dpi;
    HFONT font;
    bool status_error;
} Settings;

static Settings g_settings;

static UINT
dpi_for(HWND window)
{
    typedef UINT(WINAPI * GetDpiForWindowFn)(HWND);
    HMODULE user = GetModuleHandleW(L"user32.dll");
    GetDpiForWindowFn f = user ? (GetDpiForWindowFn)(void (*)(void))GetProcAddress(user, "GetDpiForWindow") : NULL;
    if (f && window)
        return f(window);
    HDC dc = GetDC(NULL);
    UINT dpi = dc ? (UINT)GetDeviceCaps(dc, LOGPIXELSY) : 96;
    if (dc)
        ReleaseDC(NULL, dc);
    return dpi ? dpi : 96;
}

static int
px(int v)
{
    return MulDiv(v, (int)g_settings.dpi, 96);
}

/* Message font (Segoe UI / Tahoma) at this window's DPI. */
static HFONT
message_font(UINT dpi)
{
    NONCLIENTMETRICSW ncm;
    memset(&ncm, 0, sizeof ncm);
    ncm.cbSize = sizeof ncm; /* built for XP's layout, which every version accepts */
    typedef BOOL(WINAPI * SpiForDpiFn)(UINT, UINT, PVOID, UINT, UINT);
    HMODULE user = GetModuleHandleW(L"user32.dll");
    SpiForDpiFn f = user ? (SpiForDpiFn)(void (*)(void))GetProcAddress(user, "SystemParametersInfoForDpi") : NULL;
    if (f && f(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0, dpi))
        return CreateFontIndirectW(&ncm.lfMessageFont);
    if (!SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0))
        return (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    UINT sys = dpi_for(NULL);
    ncm.lfMessageFont.lfHeight = MulDiv(ncm.lfMessageFont.lfHeight, (int)dpi, (int)sys);
    return CreateFontIndirectW(&ncm.lfMessageFont);
}

static void
layout(void)
{
    HFONT old = g_settings.font;
    g_settings.font = message_font(g_settings.dpi);
    for (size_t i = 0; i < sizeof CTLS / sizeof *CTLS; i++) {
        HWND c = GetDlgItem(g_settings.window, CTLS[i].id);
        if (!c)
            continue;
        if (CTLS[i].id != ID_SPIN)
            SetWindowPos(c, NULL, px(CTLS[i].x), px(CTLS[i].y), px(CTLS[i].w), px(CTLS[i].h),
                         SWP_NOZORDER | SWP_NOACTIVATE);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_settings.font, TRUE);
    }
    /* The up-down control re-attaches to its resized buddy. */
    HWND spin = GetDlgItem(g_settings.window, ID_SPIN);
    SendMessageW(spin, UDM_SETBUDDY, (WPARAM)GetDlgItem(g_settings.window, ID_STEP), 0);
    if (old && old != (HFONT)GetStockObject(DEFAULT_GUI_FONT))
        DeleteObject(old);
}

static void
status(const char *msg, bool error)
{
    g_settings.status_error = error;
    set_text(GetDlgItem(g_settings.window, ID_STATUS), msg);
    if (error)
        MessageBeep(MB_ICONWARNING);
}

static void
settings_save_clicked(void)
{
    HWND w = g_settings.window;
    char *hk = window_text(GetDlgItem(w, ID_HOTKEY));
    char *st = window_text(GetDlgItem(w, ID_STEP));
    char *apps = window_text(GetDlgItem(w, ID_APPS));
    SettingsForm form = {
        .hotkey = hk ? hk : "",
        .scroll_step = st ? st : "",
        .apps = apps ? apps : "",
        .tray = IsDlgButtonChecked(w, ID_TRAY) == BST_CHECKED,
        .notify = IsDlgButtonChecked(w, ID_NOTIFY) == BST_CHECKED,
    };
    SettingsResult r = settings_save(g_settings.path, &g_settings.cfg, &form, windows_hotkey_valid);
    free(hk);
    free(st);
    free(apps);
    if (r >= SETTINGS_BAD_HOTKEY) {
        status(settings_message(r), true);
        int focus = r == SETTINGS_BAD_HOTKEY ? ID_HOTKEY : r == SETTINGS_BAD_STEP ? ID_STEP
                  : r == SETTINGS_BAD_APPS ? ID_APPS : 0;
        if (focus) {
            SetFocus(GetDlgItem(w, focus));
            SendDlgItemMessageW(w, focus, EM_SETSEL, 0, -1);
        }
        return;
    }
    bool login = IsDlgButtonChecked(w, ID_LOGIN) == BST_CHECKED;
    if (login != g_settings.login_was && !login_set(login, g_settings.path)) {
        status("Settings saved, but the sign-in entry could not be changed.", true);
        return;
    }
    if (r == SETTINGS_NOT_APPLIED) {
        status(settings_message(r), true);
        return;
    }
    DestroyWindow(w);
}

static LRESULT CALLBACK
settings_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    switch (message) {
    case WM_COMMAND:
        switch (LOWORD(wparam)) {
        case IDOK: settings_save_clicked(); return 0;
        case IDCANCEL: DestroyWindow(window); return 0;
        case ID_OPENFILE: open_config_file(g_settings.path); return 0;
        default: break;
        }
        break;
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wparam;
        int id = GetDlgCtrlID((HWND)lparam);
        SetBkMode(dc, TRANSPARENT);
        if (id == ID_STATUS && g_settings.status_error)
            SetTextColor(dc, RGB(0xC4, 0x2B, 0x1C));
        else
            for (size_t i = 0; i < sizeof CTLS / sizeof *CTLS; i++)
                if (CTLS[i].id == id && CTLS[i].hint)
                    SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
        return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
    }
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)lparam;
        g_settings.dpi = HIWORD(wparam);
        SetWindowPos(window, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

static void
window_rect_for_client(RECT *r, DWORD style, UINT dpi)
{
    typedef BOOL(WINAPI * AdjustForDpiFn)(LPRECT, DWORD, BOOL, DWORD, UINT);
    HMODULE user = GetModuleHandleW(L"user32.dll");
    AdjustForDpiFn f = user ? (AdjustForDpiFn)(void (*)(void))GetProcAddress(user, "AdjustWindowRectExForDpi") : NULL;
    if (!f || !f(r, style, FALSE, 0, dpi))
        AdjustWindowRectEx(r, style, FALSE, 0);
}

int
win_settings_run(const char *config_path)
{
    if (!config_path) {
        fprintf(stderr, "curuk: no config path (APPDATA unset)\n");
        return 1;
    }
    /* One window: a second `curuk settings` raises the first. */
    HANDLE once = CreateMutexW(NULL, FALSE, L"Local\\" CURUK_APP_ID L".settings");
    if (once && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(SETTINGS_CLASS, NULL);
        if (other) {
            ShowWindow(other, SW_RESTORE);
            SetForegroundWindow(other);
        }
        CloseHandle(once);
        return 0;
    }
    INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_STANDARD_CLASSES | ICC_UPDOWN_CLASS };
    InitCommonControlsEx(&icc);

    memset(&g_settings, 0, sizeof g_settings);
    g_settings.path = config_path;
    config_defaults(&g_settings.cfg);
    if (GetFileAttributesA(config_path) != INVALID_FILE_ATTRIBUTES &&
        !config_load(&g_settings.cfg, config_path))
        LOG_WARN("config %s has errors; the window shows what could be read", config_path);
    g_settings.login_was = login_enabled();

    HINSTANCE inst = GetModuleHandleW(NULL);
    WNDCLASSW cls = {
        .lpfnWndProc = settings_proc,
        .hInstance = inst,
        .hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1)),
        .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
        .hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1),
        .lpszClassName = SETTINGS_CLASS,
    };
    RegisterClassW(&cls);
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;

    /* Place on the monitor under the cursor, at that monitor's DPI. */
    POINT pt;
    GetCursorPos(&pt);
    MONITORINFO mi = { .cbSize = sizeof mi };
    GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi);
    HWND w = CreateWindowExW(WS_EX_DLGMODALFRAME, SETTINGS_CLASS, L"Curuk Settings", style,
                             mi.rcWork.left, mi.rcWork.top, 100, 100, NULL, NULL, inst, NULL);
    if (!w) {
        fprintf(stderr, "curuk: cannot create the settings window\n");
        return 1;
    }
    g_settings.window = w;
    g_settings.dpi = dpi_for(w);
    RECT r = { 0, 0, px(CLIENT_W), px(CLIENT_H) };
    window_rect_for_client(&r, style, g_settings.dpi);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    SetWindowPos(w, NULL, mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - ww) / 2,
                 mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - wh) / 2, ww, wh,
                 SWP_NOZORDER | SWP_NOACTIVATE);

    for (size_t i = 0; i < sizeof CTLS / sizeof *CTLS; i++)
        CreateWindowExW(0, CTLS[i].cls, CTLS[i].text, WS_CHILD | WS_VISIBLE | CTLS[i].style, 0, 0, 0, 0, w,
                        (HMENU)(INT_PTR)CTLS[i].id, inst, NULL);
    layout();
    SendDlgItemMessageW(w, ID_HOTKEY, EM_LIMITTEXT, KEY_MAX - 1, 0);
    SendDlgItemMessageW(w, ID_SPIN, UDM_SETRANGE, 0, MAKELPARAM(64, 1));
    set_text(GetDlgItem(w, ID_HOTKEY), g_settings.cfg.kb_open);
    char num[8], apps[CURUK_EXCLUDED_MAX * (CURUK_APP_MAX + 2)];
    snprintf(num, sizeof num, "%d", g_settings.cfg.scroll_step);
    set_text(GetDlgItem(w, ID_STEP), num);
    /* Multiline edit controls want CRLF. */
    settings_apps_text(&g_settings.cfg, apps, sizeof apps);
    char crlf[sizeof apps * 2];
    size_t o = 0;
    for (const char *p = apps; *p && o + 2 < sizeof crlf; p++) {
        if (*p == '\n')
            crlf[o++] = '\r';
        crlf[o++] = *p;
    }
    crlf[o] = 0;
    set_text(GetDlgItem(w, ID_APPS), crlf);
    CheckDlgButton(w, ID_TRAY, g_settings.cfg.tray ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(w, ID_NOTIFY, g_settings.cfg.notify ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(w, ID_LOGIN, g_settings.login_was ? BST_CHECKED : BST_UNCHECKED);

    ShowWindow(w, SW_SHOWNORMAL);
    SetForegroundWindow(w);
    SetFocus(GetDlgItem(w, ID_HOTKEY));
    SendDlgItemMessageW(w, ID_HOTKEY, EM_SETSEL, 0, -1);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        /* Tab, Enter (Save) and Esc (Cancel) like a dialog box. */
        if (IsDialogMessageW(w, &msg))
            continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (g_settings.font && g_settings.font != (HFONT)GetStockObject(DEFAULT_GUI_FONT))
        DeleteObject(g_settings.font);
    if (once)
        CloseHandle(once);
    return 0;
}
