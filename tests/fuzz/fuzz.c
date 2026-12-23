/*
 * libFuzzer harness for the two untrusted-input parsers: IPC lines (any local
 * process of the same user) and the config file. Build one target per run:
 *
 *   clang -g -O1 -fsanitize=fuzzer,address,undefined -Isrc tests/fuzz/fuzz.c \
 *         src/ipc_parse.c -o fuzz-ipc -lm
 *   clang -g -O1 -fsanitize=fuzzer,address,undefined -DFUZZ_CONFIG -Isrc \
 *         tests/fuzz/fuzz.c src/config.c src/log.c -o fuzz-config
 *   ./fuzz-ipc -max_total_time=300 -close_fd_mask=2
 */
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef FUZZ_CONFIG
#include "config.h"

int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static char path[] = "/tmp/curuk-fuzz-cfg-XXXXXX";
    static bool made;
    if (!made) {
        int fd = mkstemp(path);
        if (fd < 0)
            abort();
        close(fd);
        made = true;
    }
    /* config_set replaces the file by rename, so reopen by path each run. */
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(data, 1, size, f) != size || fclose(f) != 0)
        abort();
    Config cfg;
    config_defaults(&cfg);
    config_load(&cfg, path);
    if (!memchr(cfg.kb_open, '\0', sizeof cfg.kb_open) || cfg.scroll_step < 1 ||
        cfg.scroll_step > 64 || cfg.excluded_count < 0 || cfg.excluded_count > CURUK_EXCLUDED_MAX)
        abort();
    for (int i = 0; i < cfg.excluded_count; i++)
        if (!cfg.excluded_apps[i][0] || !memchr(cfg.excluded_apps[i], '\0', CURUK_APP_MAX))
            abort();
    /* Rewrite paths (BOM, CRLF, section insert) must survive any file. */
    config_set(path, "general", "notify", "false");
    config_set(path, "keybindings", "open", "\"\"");
    config_load(&cfg, path);
    return 0;
}
#else
#include "ipc_parse.h"

int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char *line = malloc(size + 1);
    if (!line)
        return 0;
    memcpy(line, data, size);
    line[size] = '\0';
    IpcCmd cmd;
    if (ipc_parse_command(line, &cmd)) {
        if (cmd.type <= IPC_CMD_UNKNOWN || cmd.type > IPC_CMD_RELOAD || !isfinite(cmd.a) ||
            !isfinite(cmd.b))
            abort();
        if (cmd.type == IPC_CMD_SCROLL && (fabs(cmd.a) > 32 || fabs(cmd.b) > 32))
            abort();
        if (cmd.type == IPC_CMD_MOVE && (fabs(cmd.a) > 1e8 || fabs(cmd.b) > 1e8))
            abort();
    }
    free(line);
    return 0;
}
#endif
