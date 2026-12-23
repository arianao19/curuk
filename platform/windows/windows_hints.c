#include "curuk.h"
#include "config.h"
#include "log.h"
#include "windows_hints.h"

#include <windows.h>
#include <psapi.h>
#include <stdio.h>
#include <string.h>

static bool
excluded_window(HWND window)
{
    if (!g_cfg.excluded_count) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    HANDLE process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!process) return false;
    char app[MAX_PATH];
    DWORD length = GetModuleBaseNameA(process, NULL, app, sizeof app);
    CloseHandle(process);
    return length > 0 && length < sizeof app && config_is_excluded_app(&g_cfg, app);
}

bool
windows_mark_context(CurukScope *scope)
{
    if (!scope) return false;
    memset(scope, 0, sizeof *scope);
    HWND window = GetForegroundWindow();
    RECT bounds;
    DWORD pid = 0;
    if (!window || !GetWindowRect(window, &bounds) ||
        !GetWindowThreadProcessId(window, &pid))
        return false;
    scope->excluded = excluded_window(window);
    if (scope->excluded)
        return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!process) return false;
    DWORD length = GetModuleFileNameExA(process, NULL, scope->app, sizeof scope->app);
    CloseHandle(process);
    if (!length || length >= sizeof scope->app - 1)
        return false;
    CharLowerBuffA(scope->app, length);
    scope->excluded = config_is_excluded_app(&g_cfg, scope->app);
    if (scope->excluded)
        return false;
    scope->x = bounds.left;
    scope->y = bounds.top;
    scope->w = bounds.right - bounds.left;
    scope->h = bounds.bottom - bounds.top;
    scope->identity = (uintptr_t)window;
    scope->pid = pid;
    return scope->w >= 2 && scope->h >= 2;
}
