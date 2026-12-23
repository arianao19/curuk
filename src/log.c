/*
 * log.c - minimal structured logging
 */
#include "log.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static LogLevel g_level = LOG_LEVEL_INFO;

void
log_init(void)
{
    const char *env = getenv("CURUK_LOG");
    if (!env)
        return;

    if (strcmp(env, "debug") == 0)      g_level = LOG_LEVEL_DEBUG;
    else if (strcmp(env, "info") == 0)  g_level = LOG_LEVEL_INFO;
    else if (strcmp(env, "warn") == 0)  g_level = LOG_LEVEL_WARN;
    else if (strcmp(env, "error") == 0) g_level = LOG_LEVEL_ERROR;
    else if (strcmp(env, "none") == 0)  g_level = LOG_LEVEL_NONE;
}

void
log_write(LogLevel level, const char *file, int line,
          const char *fmt, ...)
{
    static const char *labels[] = { "DEBUG", "INFO ", "WARN ", "ERROR" };

    if (level < g_level || level >= LOG_LEVEL_NONE)
        return;

    /* strip path prefix for readability */
    const char *base = strrchr(file, '/');
    base = base ? base + 1 : file;

    fprintf(stderr, "[%s] %s:%d ", labels[level], base, line);

    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);

    fputc('\n', stderr);
    /* Redirected stderr is fully buffered on some C runtimes (msvcrt): flush
       so a killed or crashed daemon still leaves its log. */
    fflush(stderr);
}
