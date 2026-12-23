#ifndef IPC_PARSE_H
#define IPC_PARSE_H

#include <stdbool.h>

typedef enum {
    IPC_CMD_UNKNOWN = 0,
    IPC_CMD_PANEL,
    IPC_CMD_MOVE,
    IPC_CMD_SCROLL,
    IPC_CMD_LEFT_CLICK,
    IPC_CMD_RIGHT_CLICK,
    IPC_CMD_MIDDLE_CLICK,
    IPC_CMD_DOUBLE_CLICK,
    IPC_CMD_QUIT,
    IPC_CMD_RELOAD,
} IpcCmdType;

typedef struct {
    IpcCmdType type;
    double a;
    double b;
} IpcCmd;

bool ipc_parse_command(const char *line, IpcCmd *out);

#endif /* IPC_PARSE_H */
