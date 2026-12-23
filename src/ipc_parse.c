#include "ipc_parse.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void
trim(char *s)
{
    char *p = s;
    size_t n;
    char extra = '\0';

    while (*p && isspace((unsigned char)*p))
        p++;
    if (p != s)
        memmove(s, p, strlen(p) + 1);
    n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1]))
        s[--n] = '\0';
    (void)extra;
}

static void
upper_ascii(char *s)
{
    for (; *s; s++)
        *s = (char)toupper((unsigned char)*s);
}

static bool
is_panel_word(char *s)
{
    if (strcmp(s, "PANEL") == 0 || strcmp(s, "GRID") == 0 || strcmp(s, "ACTIONS") == 0 ||
        strcmp(s, "OPEN") == 0)
        return true;
    return strcmp(s, "OPEN-PANEL") == 0 || strcmp(s, "OPEN_PANEL") == 0;
}

bool
ipc_parse_command(const char *line, IpcCmd *out)
{
    char buf[256];
    char extra = '\0';
    IpcCmd cmd = {0};

    if (!line || !out || strlen(line) >= sizeof buf)
        return false;
    memcpy(buf, line, strlen(line) + 1);
    trim(buf);
    upper_ascii(buf);
    if (buf[0] == '\0')
        return false;

    if (is_panel_word(buf))
        cmd.type = IPC_CMD_PANEL;
    else if (strcmp(buf, "LEFT_CLICK") == 0)
        cmd.type = IPC_CMD_LEFT_CLICK;
    else if (strcmp(buf, "RIGHT_CLICK") == 0)
        cmd.type = IPC_CMD_RIGHT_CLICK;
    else if (strcmp(buf, "MIDDLE_CLICK") == 0)
        cmd.type = IPC_CMD_MIDDLE_CLICK;
    else if (strcmp(buf, "DOUBLE_CLICK") == 0)
        cmd.type = IPC_CMD_DOUBLE_CLICK;
    else if (strcmp(buf, "QUIT") == 0)
        cmd.type = IPC_CMD_QUIT;
    else if (strcmp(buf, "RELOAD") == 0)
        cmd.type = IPC_CMD_RELOAD;
    else if (strncmp(buf, "MOVE ", 5) == 0) {
        if (sscanf(buf + 5, "%lf %lf %c", &cmd.a, &cmd.b, &extra) != 2)
            return false;
        if (!isfinite(cmd.a) || !isfinite(cmd.b) ||
            fabs(cmd.a) > 100000000.0 || fabs(cmd.b) > 100000000.0)
            return false;
        cmd.type = IPC_CMD_MOVE;
    } else if (strncmp(buf, "SCROLL ", 7) == 0) {
        if (sscanf(buf + 7, "%lf %lf %c", &cmd.a, &cmd.b, &extra) != 2)
            return false;
        if (!isfinite(cmd.a) || !isfinite(cmd.b) ||
            fabs(cmd.a) > 32.0 || fabs(cmd.b) > 32.0)
            return false;
        cmd.type = IPC_CMD_SCROLL;
    } else {
        return false;
    }
    *out = cmd;
    return true;
}
