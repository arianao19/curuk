#include "curuk.h"
#include "ipc.h"

#include <windows.h>
#include <string.h>

static const char window_class[] = "Curuk.Ipc";
static HWND ipc_window;

static HWND find_server(void)
{
    return FindWindowExA(HWND_MESSAGE, NULL, window_class, NULL);
}

static LRESULT CALLBACK
ipc_window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_COPYDATA) {
        const COPYDATASTRUCT *data = (const COPYDATASTRUCT *)lparam;
        if (!g_ops || !data || data->dwData != 0 || !data->lpData ||
            data->cbData == 0 || data->cbData > 256)
            return FALSE;
        const char *line = data->lpData;
        if (memchr(line, '\0', data->cbData) != line + data->cbData - 1)
            return FALSE;
        return ipc_dispatch_command(line);
    }
    return DefWindowProcA(window, message, wparam, lparam);
}

static bool create_server(void)
{
    /* DPI awareness comes from curuk.manifest, before any window exists. */
    const WNDCLASSA cls = {
        .lpfnWndProc = ipc_window_proc,
        .hInstance = GetModuleHandleA(NULL),
        .lpszClassName = window_class,
    };
    if (!RegisterClassA(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return false;
    ipc_window = CreateWindowExA(0, window_class, NULL, 0, 0, 0, 0, 0,
                                 HWND_MESSAGE, NULL, cls.hInstance, NULL);
    return ipc_window != NULL;
}

/* The check and the window are separate steps; the mutex keeps two daemons
   started together from both passing the check. */
bool ipc_server_start(void)
{
    HANDLE lock = CreateMutexA(NULL, FALSE, "Local\\Curuk.Ipc");
    if (lock) WaitForSingleObject(lock, 5000);
    bool ok = !find_server() && create_server();
    if (lock) {
        ReleaseMutex(lock);
        CloseHandle(lock);
    }
    return ok;
}

void ipc_server_stop(void)
{
    if (ipc_window) { DestroyWindow(ipc_window); ipc_window = NULL; }
}

const char *ipc_endpoint(void) { return window_class; }

bool ipc_peer_alive(void) { return find_server() != NULL; }

bool ipc_send_command(const char *cmd)
{
    HWND server = find_server();
    if (!server || !cmd) return false;
    size_t size = strlen(cmd) + 1;
    if (size > 256) return false;
    COPYDATASTRUCT data = { .cbData = (DWORD)size, .lpData = (void *)cmd };
    DWORD_PTR accepted = 0;
    return SendMessageTimeoutA(server, WM_COPYDATA, 0, (LPARAM)&data,
                               SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &accepted) != 0
           && accepted != 0;
}
