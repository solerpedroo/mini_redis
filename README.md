# MiniRedis

Servidor de dados em memória, em C17, inspirado no Redis. O núcleo usa estruturas próprias: a primeira delas é uma tabela hash com encadeamento separado. Não há compatibilidade com o protocolo RESP nem com o `redis-server`.

Este repositório está na **fase 8**. O servidor TCP escuta em `127.0.0.1:6379` com workers, TTL, LRU, inteiros, listas, snapshot e um benchmark à parte.

## O que esta fase entrega

- Valor `STRING`, com cópia profunda e liberação explícita.
- Datastore em memória. `SET` substitui a chave. Chave de 1 a 256 bytes, valor até 1 MiB.
- Teto opcional de memória (`max_memory_bytes`). É a soma dos tamanhos de chaves e valores, não o RSS. Zero desliga o teto. Estourar o teto devolve erro e mantém o valor antigo.
- Parser de linha com aspas e escapes `\\ \" \n \r \t`.
- Respostas no framing descrito em `docs/protocol.md`.
- Servidor e CLI separados. Várias linhas no mesmo `recv`, linha cortada em vários `send` e escrita parcial são tratadas. SIGINT/SIGTERM só armam uma flag; `mr_server_run` junta os workers antes de voltar.
- Pool fixo (`--workers`, padrão 4) e fila limitada (`--max-clients`, padrão 128). O mutex do datastore cobre SET/GET/DEL/EXISTS, TTL e LRU. `recv` e `send` ficam fora dele.
- `EXPIRE`, `TTL` e `PERSIST`. Chave expirada some na leitura e numa varredura curta a cada comando. O prazo usa `CLOCK_MONOTONIC`.
- Teto `--max-memory` (soma de chaves e valores; `0` desliga). `noeviction` recusa a escrita. `allkeys-lru` remove a chave menos usada. `GET` e `EXISTS` de chave viva atualizam a LRU. A estimativa de `mr_store_get_stats` soma também as entradas e os buckets; isso não entra no teto.

- `INCR` e `DECR` em inteiro de 64 bits. Não convertem string nem lista. Estouro deixa o valor como estava.
- Lista com `LPUSH`, `RPUSH`, `LPOP`, `RPOP` e `LRANGE`. A cabeça é o índice 0. Índice negativo conta da cauda. Lista vazia continua sendo uma chave.
- `SAVE` grava um snapshot `MRDB` versão 1 (little-endian, CRC-32). `--snapshot ARQUIVO` carrega esse arquivo na subida, se ele existir, e vira o caminho do `SAVE` sem argumento. Arquivo ausente começa com banco vazio. Arquivo inválido faz o processo sair sem escutar. O load só troca o banco depois de validar o arquivo inteiro.
- O snapshot não é durável por operação: o que não passou por `SAVE` se perde num crash. O mutex só cobre a cópia; o `fsync` fica fora. A ordem LRU não é gravada. Chave já vencida no horário de parede não volta. O prazo de execução continua monotônico; no arquivo ele vira milissegundos UTC.
- `INFO` e `STATS` devolvem o mesmo relatório em texto. `hits` e `misses` vêm do `GET`. `estimate_bytes` não é o RSS do processo.
- `mini-redis-benchmark` mede RTT de `GET`, `SET` ou uma mistura, com vários clientes e warmup. O número não inclui a carga inicial. Metodologia e uma medição desta máquina estão em `docs/benchmark.md`. O roteiro de apresentação está em `docs/demo.md`.
- `DBSIZE` conta só chaves vivas. `KEYS *` lista essas chaves, no máximo 10000. `FLUSHALL` esvazia a memória e deixa o arquivo de snapshot como está.
- `--config config/redis.conf` lê `chave=valor`. Um argumento na linha de comando cobre o arquivo. Sem `--config`, os padrões continuam os de sempre (sem teto de memória e sem snapshot). O exemplo grava em `./data/`, e esse diretório só é criado quando há um caminho de snapshot.

Um cliente ocioso segura um worker por até 30 segundos. Dois CLIs podem falar com o servidor ao mesmo tempo.

## Build no Fedora

Dependências:

```bash
sudo dnf install gcc cmake make libasan libubsan libtsan
```

Debug com AddressSanitizer e UndefinedBehaviorSanitizer:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DMR_ENABLE_SANITIZERS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

ThreadSanitizer vai num build à parte (não combina com ASan). `libtsan` precisa estar instalado:

```bash
cmake -S . -B build-tsan -DCMAKE_BUILD_TYPE=Debug -DMR_ENABLE_SANITIZERS=OFF -DMR_ENABLE_TSAN=ON
cmake --build build-tsan --parallel
ctest --test-dir build-tsan --output-on-failure
```

## Executar

```bash
./build/mini-redis-server --bind 127.0.0.1 --port 6379 --workers 4 --max-clients 128 --max-memory 0 --eviction noeviction --snapshot dados.mrdb --config config/redis.conf
./build/mini-redis-cli --host 127.0.0.1 --port 6379
```

A linha de comando cobre o arquivo. `--max-memory 0` e `--snapshot dados.mrdb` vencem os valores de `config/redis.conf`.

No prompt: `SET nome Pedro`, `GET nome`, `DEL nome`, `INFO`, `quit`. Outro `mini-redis-cli` pode usar a mesma chave ao mesmo tempo. Um comando avulso também funciona: `./build/mini-redis-cli --port 6379 PING`.

Medição em Release, sem sanitizer:

```bash
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release -DMR_ENABLE_SANITIZERS=OFF
cmake --build build-release --parallel
./build-release/mini-redis-server --bind 127.0.0.1 --port 6379 --workers 4
./build-release/mini-redis-benchmark --requests 100000 --clients 10 --command GET --keyspace 1000 --warmup 1000
```

`libasan` e `libubsan` são necessários só para `-DMR_ENABLE_SANITIZERS=ON`. `libtsan` só para `-DMR_ENABLE_TSAN=ON`. Sem a biblioteca o link falha; os testes também podem ser gerados com os dois flags em `OFF`.

## Layout atual

```text
include/common/    status, alloc, log, bytes
include/core/      value, hashtable, datastore
include/commands/  parser, executor
include/network/   sockets e servidor
include/persistence/ snapshot
include/config/    arquivo chave=valor
config/redis.conf  exemplo de configuração
src/main.c         binário do servidor
client/main.c      binário da CLI
benchmark/main.c   cliente de medição
tests/             unitários e integration_*.py
docs/              protocol.md, architecture.md, benchmark.md e demo.md
```

## Contrato de memória da tabela

`mr_ht_insert` só passa a ser dono da entrada quando retorna `MR_OK`. Se a memória acabar no rehash, a entrada continua com quem chamou e a tabela não muda. `mr_ht_remove` devolve a entrada para o chamador liberar com `mr_entry_free`. `mr_ht_find` devolve um ponteiro emprestado, válido até a próxima escrita na tabela.
