#include "curuk.h"
#include "ipc.h"
#include "ipc_parse.h"
#include "log.h"
#include "panel.h"
#include "shell.h"

bool
ipc_dispatch_command(const char *line)
{
    Point cursor = {0};
    IpcCmd cmd = {0};

    LOG_DEBUG("ipc command: %s", line);
    if (!ipc_parse_command(line, &cmd)) {
        LOG_WARN("unknown IPC command: %s", line);
        return false;
    }
    switch (cmd.type) {
    case IPC_CMD_PANEL:
        panel_open();
        break;
    case IPC_CMD_LEFT_CLICK:
        g_ops->mouse_position(&cursor);
        g_ops->mouse_click(MOUSE_LEFT, cursor.x, cursor.y);
        break;
    case IPC_CMD_RIGHT_CLICK:
        g_ops->mouse_position(&cursor);
        g_ops->mouse_click(MOUSE_RIGHT, cursor.x, cursor.y);
        break;
    case IPC_CMD_MIDDLE_CLICK:
        g_ops->mouse_position(&cursor);
        g_ops->mouse_click(MOUSE_MIDDLE, cursor.x, cursor.y);
        break;
    case IPC_CMD_DOUBLE_CLICK:
        g_ops->mouse_position(&cursor);
        g_ops->mouse_dclick(cursor.x, cursor.y);
        break;
    case IPC_CMD_MOVE:
        g_ops->mouse_move(cmd.a, cmd.b);
        break;
    case IPC_CMD_SCROLL:
        g_ops->mouse_scroll(cmd.a, cmd.b);
        break;
    case IPC_CMD_QUIT:
        g_ops->quit();
        break;
    case IPC_CMD_RELOAD:
        return curuk_reload();
    default:
        return false;
    }
    return true;
}
