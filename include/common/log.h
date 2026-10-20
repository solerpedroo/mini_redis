#ifndef MR_LOG_H
#define MR_LOG_H

/*
 * Logger mínimo para stderr.
 * Quanto maior o nível configurado, mais mensagens aparecem:
 * ERROR < WARN < INFO < DEBUG.
 * O padrão é INFO. O handler de sinal do servidor (fase 3) não deve
 * chamar este logger: fprintf não é async-signal-safe.
 */

typedef enum mr_log_level {
    MR_LOG_ERROR = 0,
    MR_LOG_WARN = 1,
    MR_LOG_INFO = 2,
    MR_LOG_DEBUG = 3
} mr_log_level;

void mr_log_set_level(mr_log_level level);
mr_log_level mr_log_get_level(void);
void mr_log(mr_log_level level, const char *fmt, ...);

#endif
