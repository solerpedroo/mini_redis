# MiniRedis

Servidor de dados em memória, em C17, inspirado no Redis. O núcleo usa estruturas próprias: a primeira delas é uma tabela hash com encadeamento separado. Não há compatibilidade com o protocolo RESP nem com o `redis-server`.

Este repositório está na **fase 1**. O que já funciona é a fundação do projeto e a tabela hash. Datastore, comandos, soquete TCP, cache e snapshot vêm nas fases seguintes, descritas em `IMPLEMENTATION_PLAN.md`.

## O que esta fase entrega

- Códigos de erro (`MR_OK`, `MR_ERR_NOMEM`, …), alocação com checagem de overflow e um logger simples em stderr.
- Tabela hash FNV-1a 64-bit.
- Inserir, buscar, substituir e remover chave.
- Crescimento automático quando a ocupação passa de 0,75 (o número de buckets dobra).
- Testes de colisão na mesma lista, falha de alocação no rehash e 100 mil chaves.

A tabela ainda não guarda valor, TTL nem ordem de uso. Uma entrada é a chave e o elo para a próxima colisão. Também não é thread-safe: o mutex entra junto com o datastore.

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
include/common/   status, alloc, log
include/core/     hashtable
src/common/       implementação da fundação
src/core/         tabela hash
tests/            fundação e hash table
```

## Contrato de memória da tabela

`mr_ht_insert` só passa a ser dono da entrada quando retorna `MR_OK`. Se a memória acabar no rehash, a entrada continua com quem chamou e a tabela não muda. `mr_ht_remove` devolve a entrada para o chamador liberar com `mr_entry_free`. `mr_ht_find` devolve um ponteiro emprestado, válido até a próxima escrita na tabela.
