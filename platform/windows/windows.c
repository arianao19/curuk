#include "curuk.h"
#include "hotkey.h"
#include "ipc.h"
#include "keys.h"
#include "log.h"
#include "panel.h"
#include "platform_draw.h"
#include "shell.h"
#include "windows_hints.h"
#include "windows_shell.h"

#include <windows.h>
#include <limits.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#ifndef MOUSEEVENTF_HWHEEL
#define MOUSEEVENTF_HWHEEL 0x1000
#endif

#define CURUK_KEY_MESSAGE (WM_APP + 1)

static const char overlay_class[] = "Curuk.Overlay";
static const char shade_class[] = "CurukShade";
static HWND overlay;
static HHOOK keyboard_hook;
static HDC draw_dc;
static RECT overlay_bounds;
static UINT open_key;
static UINT open_modifiers;
static bool swallowed[256];
static DWORD swallowed_time; /* of the last press the grid took */
static bool open_held; /* open chord still down: its auto-repeat must not toggle */
static bool frontmost;
#define SURFACE_TIMER 1
#define GLIDE_TIMER 2
static LONGLONG glide_at;
static Rect painted; /* panel_extent() of the last draw */
static HWND shade; /* scrim under the colour-keyed overlay, only while the grid is open */
static COLORREF transparency_key;

static LONG bounded_long(double value)
{
    if (value < LONG_MIN) return LONG_MIN;
    if (value > LONG_MAX) return LONG_MAX;
    return (LONG)value;
}

static void mouse_position(Point *p)
{
    POINT cursor = {0};
    GetCursorPos(&cursor);
    if (p) *p = (Point){ cursor.x, cursor.y };
}

static void mouse_move(double x, double y)
{
    SetCursorPos(bounded_long(x), bounded_long(y));
}

/* SendInput presses physical buttons; Windows swaps them for left-handed users. */
static MouseBtn physical(MouseBtn btn)
{
    if (btn == MOUSE_MIDDLE || !GetSystemMetrics(SM_SWAPBUTTON)) return btn;
    return btn == MOUSE_LEFT ? MOUSE_RIGHT : MOUSE_LEFT;
}

static void mouse_clicks(MouseBtn btn, double x, double y, UINT count)
{
    static const DWORD flags[][2] = {
        [MOUSE_LEFT] = { MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP },
        [MOUSE_RIGHT] = { MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP },
        [MOUSE_MIDDLE] = { MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP },
    };
    INPUT events[4] = {0};
    btn = physical(btn);
    if (!SetCursorPos(bounded_long(x), bounded_long(y))) return;
    for (UINT i = 0; i < count * 2; i++) {
        events[i].type = INPUT_MOUSE;
        events[i].mi.dwFlags = flags[btn][i % 2];
    }
    SendInput(count * 2, events, sizeof *events);
}

static void mouse_click(MouseBtn btn, double x, double y) { mouse_clicks(btn, x, y, 1); }
static void mouse_dclick(double x, double y) { mouse_clicks(MOUSE_LEFT, x, y, 2); }

/* Pixel to SendInput's 0..65535 range, rounded up so it maps back exactly. */
static LONG absolute(double at, int origin, int size)
{
    return bounded_long(((at - origin) * 65536.0 + size - 1) / size);
}

/* Press at the anchor, held move, release at the drop, queued as one batch.
   SetCursorPos would do for the position, but sends the app no held move. */
static bool mouse_drag(double x0, double y0, double x1, double y1)
{
    int left = GetSystemMetrics(SM_XVIRTUALSCREEN), top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int width = GetSystemMetrics(SM_CXVIRTUALSCREEN), height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    INPUT events[3] = {0};
    bool right = physical(MOUSE_LEFT) == MOUSE_RIGHT;
    if (width <= 0 || height <= 0) return false;
    if (!SetCursorPos(bounded_long(x0), bounded_long(y0))) return false;
    events[0].mi.dwFlags = right ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_LEFTDOWN;
    events[1].mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    events[1].mi.dx = absolute(x1, left, width);
    events[1].mi.dy = absolute(y1, top, height);
    events[2].mi.dwFlags = right ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP;
    for (int i = 0; i < 3; i++) events[i].type = INPUT_MOUSE;
    UINT sent = SendInput(3, events, sizeof *events);
    if (sent == 1 || sent == 2) SendInput(1, &events[2], sizeof *events); /* never leave it held */
    return sent == 3;
}

static void mouse_scroll(double dx, double dy)
{
    /* Applications scroll sideways when Shift is held, so lift it for the wheel. */
    static const WORD shift[2] = { VK_LSHIFT, VK_RSHIFT };
    bool down[2];
    INPUT events[6] = {0};
    UINT count = 0;
    for (int i = 0; i < 2; i++) {
        down[i] = GetAsyncKeyState(shift[i]) < 0;
        if (!down[i]) continue;
        events[count].type = INPUT_KEYBOARD;
        events[count].ki.wVk = shift[i];
        events[count++].ki.dwFlags = KEYEVENTF_KEYUP;
    }
    if (dy != 0) {
        events[count].type = INPUT_MOUSE;
        events[count].mi.dwFlags = MOUSEEVENTF_WHEEL;
        events[count++].mi.mouseData = (DWORD)bounded_long(-dy * WHEEL_DELTA);
    }
    if (dx != 0 && LOBYTE(LOWORD(GetVersion())) >= 6) {
        events[count].type = INPUT_MOUSE;
        events[count].mi.dwFlags = MOUSEEVENTF_HWHEEL;
        events[count++].mi.mouseData = (DWORD)bounded_long(dx * WHEEL_DELTA);
    }
    for (int i = 0; i < 2; i++) {
        if (!down[i]) continue;
        events[count].type = INPUT_KEYBOARD;
        events[count++].ki.wVk = shift[i];
    }
    if (count) SendInput(count, events, sizeof *events);
}

static void screen_bounds(Point at, Rect *r)
{
    POINT point = { bounded_long(at.x), bounded_long(at.y) };
    HMONITOR monitor = MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info = { .cbSize = sizeof info };
    if (!GetMonitorInfoA(monitor, &info)) {
        RECT b = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
        *r = (Rect){ b.left, b.top, b.right - b.left, b.bottom - b.top };
        return;
    }
    RECT b = info.rcMonitor;
    *r = (Rect){ b.left, b.top, b.right - b.left, b.bottom - b.top };
}

typedef struct { Rect *out; int n, max; } ScreenList;

static BOOL CALLBACK add_screen(HMONITOR monitor, HDC dc, LPRECT b, LPARAM param)
{
    (void)monitor; (void)dc;
    ScreenList *list = (ScreenList *)param;
    if (list->n == list->max) return FALSE;
    list->out[list->n++] = (Rect){ b->left, b->top, b->right - b->left, b->bottom - b->top };
    return TRUE;
}

static int screens(Rect *out, int max)
{
    ScreenList list = { out, 0, max };
    EnumDisplayMonitors(NULL, NULL, add_screen, (LPARAM)&list);
    return list.n;
}

static COLORREF rgb(uint32_t argb)
{
    return RGB((argb >> 16) & 255, (argb >> 8) & 255, argb & 255);
}

static RECT draw_bounds(Rect r)
{
    return (RECT){
        .left = bounded_long(r.x - overlay_bounds.left),
        .top = bounded_long(r.y - overlay_bounds.top),
        .right = bounded_long(r.x + r.w - overlay_bounds.left),
        .bottom = bounded_long(r.y + r.h - overlay_bounds.top),
    };
}

static void draw_fill_rect(Rect r, uint32_t argb)
{
    if (!draw_dc || !(argb >> 24)) return;
    RECT b = draw_bounds(r);
    SetDCBrushColor(draw_dc, rgb(argb));
    FillRect(draw_dc, &b, GetStockObject(DC_BRUSH));
}

static void draw_rect(Rect r, uint32_t argb, double line_width)
{
    if (!draw_dc || !(argb >> 24)) return;
    RECT b = draw_bounds(r);
    HPEN pen = CreatePen(PS_SOLID, bounded_long(line_width), rgb(argb));
    if (!pen) return;
    HGDIOBJ old_pen = SelectObject(draw_dc, pen);
    HGDIOBJ old_brush = SelectObject(draw_dc, GetStockObject(NULL_BRUSH));
    Rectangle(draw_dc, b.left, b.top, b.right, b.bottom);
    SelectObject(draw_dc, old_brush);
    SelectObject(draw_dc, old_pen);
    DeleteObject(pen);
}

static void draw_text(double x, double y, const char *text, uint32_t argb, double font_size)
{
    if (!draw_dc || !(argb >> 24)) return;
    HFONT font = CreateFontA(-bounded_long(font_size), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, NONANTIALIASED_QUALITY,
        FIXED_PITCH | FF_MODERN, "Courier New");
    if (!font) return;
    HGDIOBJ old_font = SelectObject(draw_dc, font);
    SetBkMode(draw_dc, TRANSPARENT);
    SetTextAlign(draw_dc, TA_BASELINE | TA_LEFT);
    SetTextColor(draw_dc, rgb(argb));
    WCHAR wide[CURUK_LABEL_MAX];
    int n = MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, CURUK_LABEL_MAX);
    TextOutW(draw_dc, bounded_long(x - overlay_bounds.left),
             bounded_long(y - overlay_bounds.top), wide, n > 0 ? n - 1 : 0);
    SelectObject(draw_dc, old_font);
    DeleteObject(font);
}

/* DPI awareness comes from curuk.manifest; this only reads the result. */
typedef UINT (WINAPI *dpi_window_fn)(HWND);

static UINT window_dpi(HWND window)
{
    static dpi_window_fn for_window;
    static bool looked;
    if (!looked) {
        HMODULE user32 = GetModuleHandleA("user32.dll");
        if (user32) for_window = (dpi_window_fn)(void (*)(void))GetProcAddress(user32, "GetDpiForWindow");
        looked = true;
    }
    UINT dpi = for_window ? for_window(window) : 0;
    if (!dpi) {
        HDC dc = GetDC(NULL);
        if (dc) { dpi = (UINT)GetDeviceCaps(dc, LOGPIXELSX); ReleaseDC(NULL, dc); }
    }
    return dpi ? dpi : 96;
}

static void overlay_show(Rect r)
{
    overlay_bounds = (RECT){ (LONG)r.x, (LONG)r.y, (LONG)(r.x + r.w), (LONG)(r.y + r.h) };
    transparency_key = RGB(255, 0, 255);
    SetLayeredWindowAttributes(overlay, transparency_key, 255, LWA_COLORKEY);
    SetWindowPos(overlay, HWND_TOPMOST, (int)r.x, (int)r.y, (int)r.w, (int)r.h,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (!shade) {
        shade = CreateWindowExA(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE |
                                WS_EX_TOOLWINDOW | WS_EX_TOPMOST, shade_class, "", WS_POPUP,
                                0, 0, 0, 0, NULL, NULL, GetModuleHandleA(NULL), NULL);
        if (shade) SetLayeredWindowAttributes(shade, 0, PANEL_SCRIM_ALPHA, LWA_ALPHA);
    }
    if (shade)
        SetWindowPos(shade, overlay, (int)r.x, (int)r.y, (int)r.w, (int)r.h,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
    platform_draw_set_scale(window_dpi(overlay) / 96.0);
    InvalidateRect(overlay, NULL, FALSE);
    frontmost = true;
}

static void overlay_hide(void)
{
    frontmost = false;
    ShowWindow(overlay, SW_HIDE);
    SetTimer(overlay, SURFACE_TIMER, 10000, NULL);
    if (shade) DestroyWindow(shade); /* drops its full-screen surface */
    shade = NULL;
}

static void overlay_draw(Rect rect)
{
    (void)rect;
    Rect now = panel_extent(), r = rect_union(painted, now);
    painted = now;
    RECT b = draw_bounds(r);
    InflateRect(&b, 2, 2); /* pen widths are rounded */
    if (overlay) InvalidateRect(overlay, &b, FALSE);
}

static LONGLONG clock_now(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

static void overlay_animate(bool on)
{
    glide_at = clock_now();
    if (on) SetTimer(overlay, GLIDE_TIMER, USER_TIMER_MINIMUM, NULL);
    else KillTimer(overlay, GLIDE_TIMER);
}

static void glide_step(void)
{
    /* The secure desktop (UAC, lock) keeps a release from the hook. A key that is
       down repeats at least once a second, so silence means it is up. */
    if (GetTickCount() - swallowed_time > 1500) {
        panel_key_up(0);
        return;
    }
    LARGE_INTEGER hz;
    LONGLONG now = clock_now();
    QueryPerformanceFrequency(&hz);
    double dt = (double)(now - glide_at) / (double)hz.QuadPart;
    glide_at = now;
    panel_tick(dt);
}

static bool overlay_frontmost(void) { return frontmost; }

static LRESULT CALLBACK
overlay_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == CURUK_KEY_MESSAGE) {
        if (lparam) panel_key_up((int)wparam);
        else panel_key((int)wparam);
        return 0;
    }
    if (message == WM_PAINT) {
        PAINTSTRUCT paint;
        draw_dc = BeginPaint(window, &paint);
        SetDCBrushColor(draw_dc, transparency_key);
        FillRect(draw_dc, &paint.rcPaint, GetStockObject(DC_BRUSH));
        Rect r = { overlay_bounds.left, overlay_bounds.top,
                   overlay_bounds.right - overlay_bounds.left,
                   overlay_bounds.bottom - overlay_bounds.top };
        panel_draw(r);
        EndPaint(window, &paint);
        draw_dc = NULL;
        return 0;
    }
    if (message == WM_TIMER && wparam == GLIDE_TIMER) {
        glide_step();
        return 0;
    }
    if (message == WM_TIMER && wparam == SURFACE_TIMER) {
        /* A hidden window keeps its full-screen surface (59 MB at 5K). Shrinking it
           costs the next open about 13 ms, so wait until the grid is idle. */
        KillTimer(window, SURFACE_TIMER);
        if (!frontmost)
            SetWindowPos(window, NULL, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOZORDER);
        return 0;
    }
    if (message == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcA(window, message, wparam, lparam);
}

static UINT pressed_modifiers(void)
{
    UINT m = 0;
    if (GetAsyncKeyState(VK_CONTROL) < 0) m |= MOD_CONTROL;
    if (GetAsyncKeyState(VK_MENU) < 0) m |= MOD_ALT;
    if (GetAsyncKeyState(VK_SHIFT) < 0) m |= MOD_SHIFT;
    if (GetAsyncKeyState(VK_LWIN) < 0 || GetAsyncKeyState(VK_RWIN) < 0) m |= MOD_WIN;
    return m;
}

/* Set 1 scan code of a row's first key; the rest follow in order. */
static const BYTE scan_rows[4] = { 0x02, 0x10, 0x1e, 0x2c };

static UINT scan_of_us(int us)
{
    int row, col;
    return us_position(us, &row, &col) ? scan_rows[row] + (UINT)col : 0;
}

static int us_of_scan(DWORD scan)
{
    for (int row = 0; row < 4; row++)
        if (scan >= scan_rows[row] && scan < scan_rows[row] + 10u)
            return us_rows[row][scan - scan_rows[row]];
    return 0;
}

/* Layout of the focused window: each thread has its own. */
static bool key_label(char us, char out[CURUK_LABEL_MAX])
{
    HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(), NULL));
    UINT scan = scan_of_us(us), vk = MapVirtualKeyExW(scan, MAPVK_VSC_TO_VK, layout);
    UINT mapped = MapVirtualKeyExW(vk, MAPVK_VK_TO_CHAR, layout);
    WCHAR c = (WCHAR)mapped, typed[4];
    /* `mapped` is always Latin for letter keys, so ask what the key types. Not
       for accent keys (top bit): that would change what the user types next. */
    static const BYTE no_keys_down[256];
    if (vk && !(mapped >> 31) &&
        ToUnicodeEx(vk, scan, no_keys_down, typed, 4, 0, layout) == 1)
        c = typed[0];
    if (!vk || c <= ' ') return false;
    CharLowerBuffW(&c, 1);
    int n = WideCharToMultiByte(CP_UTF8, 0, &c, 1, out, CURUK_LABEL_MAX - 1, NULL, NULL);
    out[n] = '\0';
    return n > 0;
}

static int key_code(DWORD key, DWORD scan)
{
    if (key >= VK_NUMPAD0 && key <= VK_NUMPAD9) return (int)(key - VK_NUMPAD0 + '0');
    switch (key) {
    case VK_ESCAPE: return 27;
    case VK_RETURN: return '\r';
    case VK_TAB: return '\t';
    case VK_BACK: case VK_DELETE: return 127;
    case VK_UP: return 0x81;
    case VK_DOWN: return 0x82;
    case VK_LEFT: return 0x83;
    case VK_RIGHT: return 0x84;
    case VK_PRIOR: return KEY_PAGE_UP;
    case VK_NEXT: return KEY_PAGE_DOWN;
    case VK_SPACE: return ' ';
    default: break;
    }
    int us = us_of_scan(scan);
    if (us) return us;
    /* No known position (injected without a scan code): go by the character. */
    UINT c = MapVirtualKeyA(key, MAPVK_VK_TO_CHAR);
    if (c >= 0x20 && c <= 0x7e) return (int)c;
    return 0;
}

static LRESULT CALLBACK
keyboard_proc(int code, WPARAM event, LPARAM lparam)
{
    if (code == HC_ACTION) {
        const KBDLLHOOKSTRUCT *key = (const KBDLLHOOKSTRUCT *)lparam;
        DWORD vk = key->vkCode;
        if (vk < sizeof swallowed / sizeof *swallowed) {
            if (event == WM_KEYUP || event == WM_SYSKEYUP) {
                if (vk == open_key) open_held = false;
                if (swallowed[vk]) {
                    swallowed[vk] = false;
                    int up = key_code(vk, key->flags & LLKHF_EXTENDED ? 0 : key->scanCode);
                    if (up) PostMessageA(overlay, CURUK_KEY_MESSAGE, (WPARAM)up, 1);
                    return 1;
                }
            } else if (g_mode == MODE_PANEL) {
                /* The open chord dismisses (Esc toggle), never acts as a grid key. */
                if (open_key && vk == open_key && pressed_modifiers() == open_modifiers) {
                    swallowed[vk] = true;
                    swallowed_time = key->time;
                    if (!open_held) PostMessageA(overlay, CURUK_KEY_MESSAGE, (WPARAM)27, 0);
                    return 1;
                }
                int k = key_code(vk, key->flags & LLKHF_EXTENDED ? 0 : key->scanCode);
                if (k) {
                    swallowed[vk] = true;
                    swallowed_time = key->time;
                    if (pressed_modifiers() & MOD_SHIFT) k |= KEY_SHIFT;
                    PostMessageA(overlay, CURUK_KEY_MESSAGE, (WPARAM)k, 0);
                    return 1;
                }
            } else if (swallowed[vk] && key->time - swallowed_time < 1500) {
                /* Repeat of a press the grid took. Repeats come at most 1 s apart; the
                   limit frees a key whose release an elevated window kept from us. */
                swallowed_time = key->time;
                return 1;
            } else if (open_key && vk == open_key && pressed_modifiers() == open_modifiers) {
                open_held = true;
            }
        }
    }
    return CallNextHookEx(NULL, code, event, lparam);
}

static bool parse_open(const char *binding, UINT *out_mods, UINT *out_key)
{
    Hotkey hk;
    if (!hotkey_parse(binding, &hk)) return false;
    UINT key = 0;
    if (hk.key >= HOTKEY_F1) key = (UINT)(VK_F1 + hk.key - HOTKEY_F1);
    else switch (hk.key) {
    case 0: return false;
    case ' ': key = VK_SPACE; break;
    case 27: key = VK_ESCAPE; break;
    case '\r': key = VK_RETURN; break;
    case '\t': key = VK_TAB; break;
    case 127: key = VK_BACK; break;
    case 0x81: key = VK_UP; break;
    case 0x82: key = VK_DOWN; break;
    case 0x83: key = VK_LEFT; break;
    case 0x84: key = VK_RIGHT; break;
    case KEY_PAGE_UP: key = VK_PRIOR; break;
    case KEY_PAGE_DOWN: key = VK_NEXT; break;
    default: {
        SHORT mapped = VkKeyScanA((char)hk.key);
        /* A character the layout lacks, or only prints shifted: its US position. */
        UINT scan = mapped == -1 || HIBYTE(mapped) ? scan_of_us(hk.key) : 0;
        key = scan ? MapVirtualKeyA(scan, MAPVK_VSC_TO_VK) : LOBYTE(mapped);
        if (!key || (mapped == -1 && !scan)) return false;
    }
    }
    *out_mods = (hk.mods & HOTKEY_CTRL ? MOD_CONTROL : 0u) | (hk.mods & HOTKEY_ALT ? MOD_ALT : 0u) |
                (hk.mods & HOTKEY_SHIFT ? MOD_SHIFT : 0u) | (hk.mods & HOTKEY_SUPER ? MOD_WIN : 0u);
    *out_key = key;
    return true;
}

static bool register_open(const char *binding)
{
    UINT mods = 0, key = 0;
    if (!parse_open(binding, &mods, &key)) return false;
    if (!RegisterHotKey(NULL, 1, mods, key)) return false;
    open_key = key;
    open_modifiers = mods;
    return true;
}

static bool hotkey_register(const char *keys, void (*cb)(void *), void *ud)
{
    (void)cb; (void)ud;
    return register_open(keys);
}

static void hotkey_unregister_all(void)
{
    if (open_key)
        UnregisterHotKey(NULL, 1);
    open_key = open_modifiers = 0;
}

static bool rebind(const char *keys)
{
    hotkey_unregister_all();
    return !keys[0] || register_open(keys);
}

bool windows_hotkey_valid(const char *keys)
{
    UINT mods = 0, key = 0;
    return keys && parse_open(keys, &mods, &key);
}

static void windows_run(void)
{
    MSG message;
    int result;
    while ((result = GetMessageA(&message, NULL, 0, 0)) > 0) {
        if (message.message == WM_HOTKEY && message.wParam == 1)
            panel_open();
        else
            DispatchMessageA(&message);
    }
    if (result < 0)
        LOG_ERR("Windows message loop failed (%lu)", (unsigned long)GetLastError());
}

static void windows_quit(void) { PostQuitMessage(0); }

static const struct platform_ops windows_ops = {
    .mouse_move = mouse_move,
    .mouse_position = mouse_position,
    .mouse_click = mouse_click,
    .mouse_dclick = mouse_dclick,
    .mouse_scroll = mouse_scroll,
    .mouse_drag = mouse_drag,
    .panel_show = overlay_show,
    .key_label = key_label,
    .panel_hide = overlay_hide,
    .panel_draw = overlay_draw,
    .panel_animate = overlay_animate,
    .panel_frontmost = overlay_frontmost,
    .panel_scope = windows_mark_context,
    .run = windows_run,
    .quit = windows_quit,
    .screen_bounds = screen_bounds,
    .screens = screens,
    .rebind = rebind,
    .notify = win_shell_notify,
    .tray_show = win_shell_tray_show,
};

int platform_settings(const char *config_path) { return win_settings_run(config_path); }

int platform_install(bool install, const char *config_path) { return win_install(install, config_path); }

void platform_init(int argc, char **argv)
{
    (void)argc; (void)argv;
    HINSTANCE instance = GetModuleHandleA(NULL);
    const WNDCLASSA cls = {
        .lpfnWndProc = overlay_proc,
        .hInstance = instance,
        .lpszClassName = overlay_class,
    };
    if (!RegisterClassA(&cls)) {
        LOG_ERR("cannot register Windows Panel class");
        exit(1);
    }
    const WNDCLASSA shade_cls = {
        .lpfnWndProc = DefWindowProcA,
        .hInstance = instance,
        .hbrBackground = GetStockObject(BLACK_BRUSH),
        .lpszClassName = shade_class,
    };
    if (!RegisterClassA(&shade_cls))
        LOG_WARN("cannot register the grid backdrop class");
    overlay = CreateWindowExA(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE |
                              WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                              overlay_class, "Curuk", WS_POPUP, 0, 0, 0, 0,
                              NULL, NULL, instance, NULL);
    if (!overlay) {
        LOG_ERR("cannot create Windows panel");
        exit(1);
    }
    g_ops = &windows_ops;
    platform_draw_set(draw_fill_rect, draw_rect, draw_text);
    keyboard_hook = SetWindowsHookExA(WH_KEYBOARD_LL, keyboard_proc, instance, 0);
    if (!keyboard_hook) {
        LOG_ERR("cannot capture Windows input (keyboard hook failed)");
        exit(1);
    }
    bool hotkey_ok = false;
    if (!g_cfg.kb_open[0]) {
        LOG_WARN("keybindings.open is empty — daemon hotkey disabled; use `curuk panel`");
    } else if (!hotkey_register(g_cfg.kb_open, NULL, NULL)) {
        LOG_WARN("failed to register Windows hotkey '%s' (already taken or invalid); "
                 "use `curuk panel` or change [keybindings] open", g_cfg.kb_open);
    } else {
        hotkey_ok = true;
    }
    if (hotkey_ok)
        LOG_INFO("curuk %s ready (Windows) — open hotkey: %s, or `curuk panel`",
                 CURUK_VERSION, g_cfg.kb_open);
    else
        LOG_INFO("curuk %s ready (Windows) — open via `curuk panel` only", CURUK_VERSION);
    if (!win_shell_start())
        LOG_WARN("notification-area icon unavailable");
    if (!hotkey_ok && g_cfg.kb_open[0]) {
        char body[160];
        snprintf(body, sizeof body, "Hotkey \"%s\" is taken or invalid. Change it in Settings.", g_cfg.kb_open);
        curuk_notify("Curuk hotkey not registered", body);
    }
    g_ops->run();
    win_shell_stop();
    hotkey_unregister_all();
    UnhookWindowsHookEx(keyboard_hook);
    DestroyWindow(overlay);
}
