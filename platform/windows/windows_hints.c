#include "curuk.h"
#include "config.h"
#include "log.h"
#include "windows_hints.h"

#include <windows.h>
#include <psapi.h>
#include <stdio.h>
#include <string.h>

bool
windows_mark_context(CurukScope *scope)
{
    if (!scope) return false;
    memset(scope, 0, sizeof *scope);
    DWORD pid = 0;
    if (!g_cfg.excluded_count || !GetWindowThreadProcessId(GetForegroundWindow(), &pid))
        return true;
    HANDLE process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!process) return true;
    char app[MAX_PATH];
    DWORD length = GetModuleFileNameExA(process, NULL, app, sizeof app);
    CloseHandle(process);
    /* The full path also matches entries that are only a file name. */
    scope->excluded = length > 0 && length < sizeof app && config_is_excluded_app(&g_cfg, app);
    return true;
}
