#ifndef MR_PARSER_H
#define MR_PARSER_H

/*
 * Parser da linha de comando, sem o '\n' final.
 * Separa por espaço, tab e '\r'. Aceita aspas duplas e os escapes
 * \\ \" \n \r \t, dentro ou fora das aspas.
 *
 * Erro de sintaxe devolve status e não derruba o processo.
 * out precisa estar zerado. Em erro, out volta zerado e pode ser destruído.
 * Os argumentos copiados pertencem ao mr_command até mr_command_destroy.
 *
 * O nome do comando fica em args[0]. Maiúsculas e minúsculas são preservadas;
 * quem compara sem diferenciar caixa é o executor.
 */

#include "common/status.h"

#include <stddef.h>

#define MR_CMD_MAX_ARGS 16u
#define MR_LINE_MAX_BYTES ((size_t)(1u << 20) + (size_t)4096u)

typedef struct mr_command {
    char *args[MR_CMD_MAX_ARGS];
    size_t arg_len[MR_CMD_MAX_ARGS];
    size_t argc;
} mr_command;

mr_status mr_parse_command(const char *line, size_t length, mr_command *out);
void mr_command_destroy(mr_command *cmd);

#endif
