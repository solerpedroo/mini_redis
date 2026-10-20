#include "common/log.h"

#include <stdarg.h>
#include <stdio.h>

static mr_log_level g_level = MR_LOG_INFO;

void mr_log_set_level(mr_log_level level)
{
    if (level < MR_LOG_ERROR || level > MR_LOG_DEBUG) {
        return;
    }
    g_level = level;
}

mr_log_level mr_log_get_level(void)
{
    return g_level;
}

static const char *level_name(mr_log_level level)
{
    switch (level) {
    case MR_LOG_ERROR:
        return "ERROR";
    case MR_LOG_WARN:
        return "WARN";
    case MR_LOG_INFO:
        return "INFO";
    case MR_LOG_DEBUG:
        return "DEBUG";
    }
    return "LOG";
}

void mr_log(mr_log_level level, const char *fmt, ...)
{
    va_list args;

    if (fmt == NULL || level > g_level) {
        return;
    }

    fprintf(stderr, "[mini-redis] %s: ", level_name(level));
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fputc('\n', stderr);
}
