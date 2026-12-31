#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "curuk.h"
#include "config.h"
#include "ipc.h"
#include "ipc_parse.h"
#include "log.h"
#include "panel.h"
#include "shell.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#endif

const struct platform_ops *g_ops = NULL;
Config g_cfg;
Mode g_mode = MODE_IDLE;

static void cleanup(void) { ipc_server_stop(); }

static void on_signal(int sig)
{
    (void)sig;
#ifndef _WIN32
    ipc_server_stop();
#endif
    _exit(0);
}

static void install_signal_handlers(void)
{
#ifdef _WIN32
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
#else
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
#endif
}

/* Started from a terminal, not a launcher. On Windows _isatty() is also true
   for NUL and for console handles a GUI process merely inherited. */
static bool
stderr_is_terminal(void)
{
#ifdef _WIN32
    DWORD mode;
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    return h && h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode);
#else
    return isatty(STDERR_FILENO);
#endif
}

static void usage(FILE *out)
{
    fprintf(out,
        "usage: curuk [options] [command]\n\n"
        "  Start without a command to run the daemon.\n"
        "  Pass a command to control an already-running instance.\n\n"
        "options:\n"
        "  -c, --config <path>   config file (default: platform-specific)\n"
        "      --no-tray         no tray / menu bar icon (terminal-only daemon)\n"
        "  -v, --version         print version\n"
        "  -h, --help            print this message\n\n"
        "commands:\n"
        "  panel | grid          open the grid\n"
        "  move <x> <y>          move the pointer\n"
        "  left_click | right_click | middle_click | double_click\n"
        "  scroll <dx> <dy>      scroll at the pointer\n"
        "  reload                re-read the config file\n"
        "  settings --tui        edit settings in the terminal\n"
        "  settings              open the settings window\n"
        "  install | uninstall   add or remove Curuk in the app launcher\n"
        "  quit                  stop the daemon\n");
}

int main(int argc, char **argv)
{
    log_init();
    const char *config_path = NULL;
    int cmd_start = -1;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(stdout);
            return 0;
        }
        if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0) {
            printf("curuk %s\n", CURUK_VERSION);
            return 0;
        }
        if ((strcmp(argv[i], "-c") == 0 || strcmp(argv[i], "--config") == 0) && i + 1 < argc) {
            config_path = argv[++i];
            continue;
        }
        if (strcmp(argv[i], "--no-tray") == 0) {
            g_no_tray = true;
            continue;
        }
        if (argv[i][0] != '-') {
            cmd_start = i;
            break;
        }
        /* Finder up to macOS 10.8 passes -psn_<number>. */
        if (strncmp(argv[i], "-psn_", 5) != 0) {
            fprintf(stderr, "curuk: unknown option or missing value: %s\n", argv[i]);
            usage(stderr);
            return 1;
        }
    }
    if (!config_path || !config_path[0])
        config_path = config_default_path();
    g_config_path = config_path;
    if (cmd_start == argc - 2 && cmd_start >= 0 &&
        strcmp(argv[cmd_start], "settings") == 0 && strcmp(argv[cmd_start + 1], "--tui") == 0)
#ifdef CURUK_WITH_TUI
        return curuk_settings_tui(config_path);
#else
    {
        fputs("This build has no terminal editor; make CURUK_WITH_TUI=1 adds it.\n", stderr);
        return curuk_settings_text(config_path);
    }
#endif
    if (cmd_start >= 0 && cmd_start == argc - 1) {
        if (strcmp(argv[cmd_start], "settings") == 0)
            return platform_settings(config_path);
        if (strcmp(argv[cmd_start], "install") == 0 || strcmp(argv[cmd_start], "uninstall") == 0)
            return platform_install(argv[cmd_start][0] == 'i', config_path);
    }
    if (cmd_start >= 0) {
        char cmd[256] = "";
        size_t used = 0;
        if (strcmp(argv[cmd_start], "open-panel") == 0 || strcmp(argv[cmd_start], "open_panel") == 0)
            snprintf(cmd, sizeof cmd, "panel");
        else {
            for (int i = cmd_start; i < argc; i++) {
                int n = snprintf(cmd + used, sizeof(cmd) - used, "%s%s", i > cmd_start ? " " : "", argv[i]);
                if (n < 0 || (size_t)n >= sizeof(cmd) - used) {
                    fprintf(stderr, "curuk: command too long\n");
                    return 1;
                }
                used += (size_t)n;
            }
        }
        IpcCmd parsed = {0};
        if (!ipc_parse_command(cmd, &parsed)) {
            fprintf(stderr, "curuk: unknown command: %s (see curuk --help)\n", cmd);
            return 1;
        }
        if (!ipc_send_command(cmd)) {
            fprintf(stderr, "curuk: could not send command via %s\n", ipc_endpoint());
            return 1;
        }
        /* `curuk quit; curuk` must not meet the old daemon on its way out. */
        for (int i = 0; parsed.type == IPC_CMD_QUIT && i < 200 && ipc_peer_alive(); i++)
#ifdef _WIN32
            Sleep(10);
#else
            nanosleep(&(struct timespec){ 0, 10000000 }, NULL);
#endif
        return 0;
    }

    config_defaults(&g_cfg);
    if (config_path && config_exists(config_path)) {
        if (!config_load(&g_cfg, config_path))
            LOG_WARN("config errors in %s — the grid stays closed until they are fixed", config_path);
        else
            LOG_INFO("loaded config from %s", config_path);
    } else {
        LOG_INFO("no config file found, using defaults");
    }
    if (!g_cfg.kb_open[0])
        LOG_INFO("keybindings.open is empty — daemon hotkey disabled; use `curuk panel`");
    panel_init();
    /* Starting the server is the one atomic test for another daemon. */
    if (!ipc_server_start()) {
        if (ipc_peer_alive()) {
            /* Started again from a launcher (no terminal): show the settings. */
            if (!stderr_is_terminal())
                return platform_settings(config_path);
            fprintf(stderr, "curuk: already running (`curuk settings`, `curuk reload` or `curuk quit`)\n");
            return 1;
        }
        /* Without it nothing stops a second daemon, and `curuk quit` cannot reach this one. */
        fprintf(stderr, "curuk: cannot start: the command socket is not available\n");
        return 1;
    }
    atexit(cleanup);
    install_signal_handlers();
    platform_init(argc, argv);
    LOG_INFO("curuk exiting");
    return 0;
}
