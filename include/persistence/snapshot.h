#ifndef MR_SNAPSHOT_H
#define MR_SNAPSHOT_H

/*
 * Snapshot do banco num arquivo versionado.
 *
 * Não é durável por operação: só o que estava na memória no momento do
 * SAVE entra no arquivo. Um crash antes do SAVE perde tudo desde o
 * último arquivo. O SAVE segura o mutex só para copiar; o disco acontece
 * depois. Dois SAVE no mesmo caminho: o último rename vence.
 *
 * Formato little-endian, versão 1. Nada é um struct C gravado direto.
 *
 *   magic 4 bytes "MRDB"
 *   uint16 version = 1
 *   uint16 reserved = 0
 *   uint32 count
 *   count registros
 *   uint32 crc32 IEEE dos bytes anteriores (polinômio 0xEDB88320)
 *
 * Registro:
 *   uint32 key_len, key
 *   uint8  type  (1 string, 2 integer, 3 list)
 *   int64  expire_unix_ms  (-1 sem prazo; senão milissegundos UTC)
 *   string: uint32 len, bytes
 *   integer: int64
 *   list: uint32 n, n vezes (uint32 len, bytes)
 *
 * O prazo em execução é o relógio monotônico. No arquivo vira horário de
 * parede, para sobreviver ao reinício. Chave já vencida nesse horário
 * não é restaurada. LOAD troca o banco inteiro só depois do arquivo
 * passar na validação; erro deixa o estado anterior intacto.
 */

#include "common/status.h"
#include "core/datastore.h"

#define MR_SNAPSHOT_VERSION 1u
#define MR_SNAPSHOT_MAX_RECORDS 1000000u

mr_status mr_snapshot_set_default_path(const char *path);
const char *mr_snapshot_default_path(void);

/* CRC-32 IEEE de um buffer. O teste confere o vetor conhecido. */
uint32_t mr_snapshot_crc32(const void *data, size_t len);

/*
 * Grava em arquivo temporário no mesmo diretório e só então faz rename.
 * path NULL usa o caminho padrão. MR_ERR_IO se o disco falhar.
 */
mr_status mr_snapshot_save(mr_datastore *db, const char *path);

/*
 * Arquivo ausente: MR_ERR_NOT_FOUND e o banco não muda.
 * Conteúdo inválido: MR_ERR_CORRUPT e o banco não muda.
 * Sucesso substitui todas as chaves.
 */
mr_status mr_snapshot_load(mr_datastore *db, const char *path);

#endif
