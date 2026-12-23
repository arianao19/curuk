/* The grid keeps its shape on every keyboard layout. Run on the desktop, next to
   a running curuk.exe; prints one line per layout and "finished".
     x86_64-w64-mingw32-gcc -O2 -o layouts.exe tests/windows/layouts.c -lgdi32
   Keys are sent as scan codes, so Windows applies the active layout to them.
   Works on Windows XP. "SHOTS" as argument saves the grid as <layout>.bmp. */
#include <windows.h>
#include <stdio.h>

static void pump(DWORD ms)
{
    DWORD end = GetTickCount() + ms;
    MSG msg;
    while ((int)(end - GetTickCount()) > 0) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        Sleep(5);
    }
}

static void tap(WORD scan)
{
    INPUT in[2] = { { .type = INPUT_KEYBOARD }, { .type = INPUT_KEYBOARD } };
    in[0].ki.wScan = in[1].ki.wScan = scan;
    in[0].ki.dwFlags = KEYEVENTF_SCANCODE;
    in[1].ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof in[0]);
    pump(60);
}

static void curuk_panel(void)
{
    STARTUPINFOA si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    char cmd[] = "curuk.exe panel";
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return;
    WaitForSingleObject(pi.hProcess, 3000);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    pump(250);
}

static void shot(const char *name, int w, int h)
{
    BITMAPFILEHEADER file = { .bfType = 0x4d42, .bfOffBits = 54, .bfSize = 54 + (DWORD)(w * h * 4) };
    BITMAPINFO info = { .bmiHeader = { sizeof info.bmiHeader, w, h, 1, 32, BI_RGB, 0, 0, 0, 0, 0 } };
    void *bits;
    HDC screen = GetDC(NULL), dc = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    SelectObject(dc, bmp);
    BitBlt(dc, 0, 0, w, h, screen, 0, 0, SRCCOPY | CAPTUREBLT);
    FILE *f = fopen(name, "wb");
    if (f) {
        fwrite(&file, 1, 14, f);
        fwrite(&info, 1, 40, f);
        fwrite(bits, 4, (size_t)(w * h), f);
        fclose(f);
    }
    DeleteDC(dc);
    DeleteObject(bmp);
    ReleaseDC(NULL, screen);
}

int main(int argc, char **argv)
{
    static const struct { const char *id, *name; } layouts[] = {
        { "00000409", "us" }, { "00010409", "dvorak" }, { "0000040c", "fr" }, { "00000407", "de" },
        { "00000419", "ru" }, { "00000408", "gr" }, { "00000401", "ara" }, { "0000040d", "il" } };
    /* scan code, column, row: S, T, B, U */
    static const int keys[][3] = { { 0x1f, 1, 1 }, { 0x14, 4, 0 }, { 0x30, 4, 2 }, { 0x16, 1, 3 } };
    /* Missing on XP. */
    BOOL (WINAPI *dpi_aware)(void) =
        (BOOL (WINAPI *)(void))(void *)GetProcAddress(GetModuleHandleA("user32"), "SetProcessDPIAware");
    if (dpi_aware) dpi_aware();
    int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    /* A window of our own covers the screen: the clicks land on nothing else. */
    HWND win = CreateWindowExW(WS_EX_TOPMOST, L"STATIC", L"layouts", WS_POPUP | WS_VISIBLE | SS_NOTIFY,
                               0, 0, w, h, NULL, NULL, NULL, NULL);
    HKL before = GetKeyboardLayout(0), had[32];
    int n_had = GetKeyboardLayoutList(32, had), failed = 0;
    pump(300);
    mouse_event(MOUSEEVENTF_LEFTDOWN | MOUSEEVENTF_LEFTUP, 0, 0, 0, 0);
    SetForegroundWindow(win);
    pump(300);
    for (size_t i = 0; i < sizeof layouts / sizeof layouts[0]; i++) {
        HKL hkl = LoadKeyboardLayoutA(layouts[i].id, KLF_NOTELLSHELL);
        if (!hkl || !ActivateKeyboardLayout(hkl, 0)) { printf("%s: not installed\n", layouts[i].name); continue; }
        pump(100);
        int bad = 0;
        for (int k = 0; k < 4; k++) {
            POINT p;
            SetCursorPos(w - 3, h / 2);
            curuk_panel();
            if (!k && argc > 1) {
                char name[32];
                snprintf(name, sizeof name, "%s.bmp", layouts[i].name);
                shot(name, w, h);
            }
            tap((WORD)keys[k][0]);
            tap(0x1c);
            pump(100);
            GetCursorPos(&p);
            int x = w * (2 * keys[k][1] + 1) / 10, y = h * (2 * keys[k][2] + 1) / 8;
            if (abs(p.x - x) > 2 || abs(p.y - y) > 2) {
                printf("%s: scan %02x went to %ld %ld, want %d %d\n", layouts[i].name, keys[k][0], p.x, p.y, x, y);
                bad = 1;
                tap(0x01);
            }
        }
        if (!bad) printf("ok %s\n", layouts[i].name);
        failed |= bad;
        ActivateKeyboardLayout(before, 0);
        int keep = 0;
        for (int j = 0; j < n_had; j++) keep |= had[j] == hkl;
        if (!keep) UnloadKeyboardLayout(hkl);
    }
    puts("finished");
    return failed;
}
