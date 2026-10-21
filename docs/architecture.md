# Arquitetura

O processo é um servidor TCP em C17. A CLI e o benchmark são outros processos. Eles só falam o protocolo de `docs/protocol.md`. Não há biblioteca do Redis no meio.

```text
mini-redis-cli          mini-redis-benchmark
        |                        |
        +----------- TCP --------+
                     |
              mini-redis-server
                     |
        fila limitada + pool fixo de workers
                     |
              parser e executor
                     |
              datastore (um mutex)
               /           \
        tabela hash      TTL e LRU
               \
            snapshot e INFO
```

## Quem chama quem

| Camada | Pode | Não pode |
|---|---|---|
| `network` | ler e escrever bytes, chamar o executor | mexer na tabela ou segurar o mutex durante `recv`/`send` |
| `commands` | usar a API pública do datastore | andar nos buckets da hash |
| `datastore` | trancar a tabela, o TTL, a LRU e os contadores | soltar o mutex no meio de um comando |
| `snapshot` | copiar o banco com o mutex, gravar o disco depois | usar ponteiro de entrada depois do unlock |
| `config` | preencher bind, porta, teto, eviction e snapshot | abrir socket |

O hash é FNV-1a com encadeamento separado. Inserir, achar e remover são O(1) no caso comum e O(n) se tudo cair no mesmo bucket. A tabela dobra quando a próxima chave passaria de 0,75 entrada por bucket. O rehash não mexe na ordem LRU.

O prazo de execução é `CLOCK_MONOTONIC`. O arquivo de snapshot guarda o equivalente em horário de parede. Chave expirada é tratada como ausente. `noeviction` recusa a escrita que não cabe. `allkeys-lru` solta a chave menos usada, menos a que está sendo atualizada.

Há um worker por conexão atendida, não uma thread nova a cada `accept`. A fila tem teto. Um cliente parado ocupa um worker até o timeout de 30 segundos.

## O que está pronto

- Tabela hash, strings, inteiros de 64 bits e listas.
- TCP, CLI, pool, TTL, LRU e teto de memória.
- `SAVE` / `--snapshot`, com arquivo temporário, `fsync` e `rename`.
- `INFO`, `STATS` e o benchmark com p50, p95 e p99.
- `DBSIZE`, `KEYS *`, `FLUSHALL`.
- `config/redis.conf` via `--config`. A linha de comando cobre o arquivo.

## O que ficou de fora

- RESP completo e compatibilidade com `redis-cli` ou `redis-server`.
- Replicação, cluster, failover e Lua.
- Durabilidade a cada comando. Só entra no disco o que passou por `SAVE`.
- Autenticação, TLS e escuta pública sem `--public`.
- `KEYS` com padrão além de `*`.
- Arquivo de configuração lido sozinho, sem `--config`.

`FLUSHALL` e `SAVE` são locais e educacionais. O padrão continua `127.0.0.1`.
