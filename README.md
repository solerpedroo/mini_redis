# MiniRedis

Servidor de dados em memória, em C17, inspirado no Redis. O núcleo usa estruturas próprias: a primeira delas é uma tabela hash com encadeamento separado. Não há compatibilidade com o protocolo RESP nem com o `redis-server`.

Este repositório está na **fase 2**. A tabela hash guarda strings, e o dispatcher local executa `PING`, `SET`, `GET`, `DEL` e `EXISTS`. Soquete TCP, cache e snapshot vêm nas fases seguintes, descritas em `IMPLEMENTATION_PLAN.md`.

## O que esta fase entrega

- Valor `STRING`, com cópia profunda e liberação explícita.
- Datastore em memória. `SET` substitui a chave. Chave de 1 a 256 bytes, valor até 1 MiB.
- Teto opcional de memória (`max_memory_bytes`). É a soma dos tamanhos de chaves e valores, não o RSS. Zero desliga o teto. Estourar o teto devolve erro e mantém o valor antigo.
- Parser de linha com aspas e escapes `\\ \" \n \r \t`.
- Respostas no framing descrito em `docs/protocol.md`.

A fase 1 continua valendo: hash FNV-1a, rehash acima de 0,75 e testes de 100 mil chaves. Ainda não há thread, TTL nem LRU.

## Build no Fedora

Dependências:

```bash
sudo dnf install gcc cmake make libasan libubsan
```

Debug com AddressSanitizer e UndefinedBehaviorSanitizer:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DMR_ENABLE_SANITIZERS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

O binário de teste fica em `build/mini-redis-tests`. Os alvos `mini-redis-server`, `mini-redis-cli` e `mini-redis-benchmark` ainda não existem.

`libasan` e `libubsan` são necessários só para `-DMR_ENABLE_SANITIZERS=ON`. Sem eles o link do build com sanitizer falha; os testes também podem ser gerados com `-DMR_ENABLE_SANITIZERS=OFF`.

## Layout atual

```text
include/common/    status, alloc, log, bytes
include/core/      value, hashtable, datastore
include/commands/  parser, executor
src/               implementação
tests/             fundação, hash, datastore e parser
docs/protocol.md   framing e comandos desta fase
```

## Contrato de memória da tabela

`mr_ht_insert` só passa a ser dono da entrada quando retorna `MR_OK`. Se a memória acabar no rehash, a entrada continua com quem chamou e a tabela não muda. `mr_ht_remove` devolve a entrada para o chamador liberar com `mr_entry_free`. `mr_ht_find` devolve um ponteiro emprestado, válido até a próxima escrita na tabela.
