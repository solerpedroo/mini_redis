#ifndef MR_EXECUTOR_H
#define MR_EXECUTOR_H

/*
 * Executa um comando já separado pelo parser.
 * Comandos: PING, SET, GET, DEL, EXISTS, EXPIRE, TTL, PERSIST,
 * INCR, DECR, LPUSH, RPUSH, LPOP, RPOP, LRANGE, SAVE, INFO, STATS,
 * DBSIZE, KEYS, FLUSHALL.
 * O nome é comparado sem diferenciar maiúsculas. Chave e valor diferenciam.
 *
 * Erro de uso (comando desconhecido, aridade, chave inválida) vira uma
 * resposta -ERR e a função devolve MR_OK: a linha foi despachada.
 * MR_ERR_NOMEM fica para quando nem a resposta de erro pôde ser montada.
 *
 * mr_response_encode escreve o framing inspirado no RESP2:
 *   +OK\r\n   +PONG\r\n   :1\r\n   $5\r\nPedro\r\n   $-1\r\n   -ERR ...\r\n
 *   *2\r\n$1\r\na\r\n$1\r\nb\r\n
 * O buffer de saída pertence ao chamador e sai por mr_bytes_free.
 * out da execução precisa estar zerado.
 */

#include "commands/parser.h"
#include "common/bytes.h"
#include "common/status.h"
#include "core/datastore.h"

#include <stdint.h>

#define MR_RESPONSE_MAX_BYTES ((size_t)4u << 20)

typedef enum mr_response_kind {
    MR_RESP_NONE = 0,
    MR_RESP_STATUS,
    MR_RESP_ERROR,
    MR_RESP_INTEGER,
    MR_RESP_BULK,
    MR_RESP_NIL,
    MR_RESP_ARRAY
} mr_response_kind;

typedef struct mr_response {
    mr_response_kind kind;
    char *text;
    size_t text_len;
    int64_t integer;
    mr_bytes *items;
    size_t item_count;
} mr_response;

mr_status mr_execute_command(mr_datastore *db, const mr_command *cmd, mr_response *out);
void mr_response_destroy(mr_response *response);
mr_status mr_response_encode(const mr_response *response, mr_bytes *out);

#endif
