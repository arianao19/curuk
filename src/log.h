/*
 * log.h - minimal structured logging
 *
 * Log levels are controlled by the CURUK_LOG environment variable:
 *   CURUK_LOG=debug   show DEBUG, INFO, WARN, ERROR
 *   CURUK_LOG=info    show INFO, WARN, ERROR  (default)
 *   CURUK_LOG=warn    show WARN, ERROR
 *   CURUK_LOG=error   show ERROR only
 *   CURUK_LOG=none    suppress all output
 *
 * All output goes to stderr.  Each line is:
 *   [LEVEL] file:line message
 */
#ifndef LOG_H
#define LOG_H

typedef enum {
    LOG_LEVEL_DEBUG = 0,
    LOG_LEVEL_INFO,
    LOG_LEVEL_WARN,
    LOG_LEVEL_ERROR,
    LOG_LEVEL_NONE,
} LogLevel;

/* Read CURUK_LOG and configure log level. Call once at startup. */
void log_init(void);

/* Internal: do not call directly. */
void log_write(LogLevel level, const char *file, int line,
               const char *fmt, ...)
#if defined(__MINGW32__) && !defined(__clang__)
    __attribute__((format(gnu_printf, 4, 5)));
#else
    __attribute__((format(printf, 4, 5)));
#endif

#define LOG_DEBUG(...) log_write(LOG_LEVEL_DEBUG, __FILE__, __LINE__, __VA_ARGS__)
#define LOG_INFO(...)  log_write(LOG_LEVEL_INFO,  __FILE__, __LINE__, __VA_ARGS__)
#define LOG_WARN(...)  log_write(LOG_LEVEL_WARN,  __FILE__, __LINE__, __VA_ARGS__)
#define LOG_ERR(...)   log_write(LOG_LEVEL_ERROR, __FILE__, __LINE__, __VA_ARGS__)

#endif /* LOG_H */
