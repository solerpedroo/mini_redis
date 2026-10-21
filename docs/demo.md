# Roteiro de demonstração

Cerca de 8 minutos. Três diferenciais para apontar em voz alta: a tabela hash é nossa, o prazo usa relógio monotônico com LRU, e o snapshot recusa arquivo inválido sem trocar o banco. O pool fixo de workers e o benchmark entram no fechamento.

Os comandos assumem o build de debug em `./build`. Se o servidor já estiver no ar, use outra porta.

## 1. Estrutura (1 min)

Abrir `include/core/hashtable.h` e mostrar `mr_hash_table`: buckets, encadeamento, `lru_head` e `lru_tail`. O hash é FNV-1a. A tabela cresce quando a próxima inserção passaria de 0,75. Isso não é o `dict` do Redis.

## 2. Testes (1 min)

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DMR_ENABLE_SANITIZERS=OFF
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Dizer que esta máquina não tinha `libasan` nem `libtsan`, então o sanitizer ficou desligado. Os testes cobrem hash, parser, TCP, TTL, LRU, tipos, snapshot e o benchmark curto.

## 3. Duas CLIs (1 min)

```bash
./build/mini-redis-server --bind 127.0.0.1 --port 6379 --workers 4
```

Em outro terminal:

```text
./build/mini-redis-cli --port 6379
SET nome Pedro
```

Em um terceiro:

```text
./build/mini-redis-cli --port 6379
GET nome
EXISTS nome
DEL nome
GET nome
```

`GET` depois do `DEL` volta nil. O segundo cliente vê o que o primeiro gravou. Quem está parado ocupa um worker, não o processo inteiro.

## 4. TTL (1 min)

No cliente que ficou aberto:

```text
SET nome Pedro
EXPIRE nome 5
TTL nome
```

Esperar 5 segundos e repetir `TTL nome` e `GET nome`. A chave some. O prazo em execução é `CLOCK_MONOTONIC`: mudar o relógio de parede não encolhe esse tempo. `SET` de novo apaga o prazo. `INCR` não apaga.

## 5. Inteiro e lista (1 min)

```text
INCR visitas
INCR visitas
LPUSH fila a
LPUSH fila b
LRANGE fila 0 -1
GET visitas
```

`INCR` cria a chave em 0 se ela não existe. `GET` num inteiro ou numa lista devolve `-ERR wrong type`. A cabeça da lista é o índice 0, então `LRANGE` mostra `b` e depois `a`.

## 6. Relatório (1 min)

```text
INFO
```

`STATS` devolve o mesmo texto. Mostrar `keys`, `used_bytes` e `estimate_bytes`: o segundo soma entradas e buckets e não é o RSS. `hits` sobe no `GET` de string viva. `misses` sobe quando a chave não está. `DBSIZE` confirma o número de chaves vivas e `KEYS *` lista os nomes. `FLUSHALL` apaga a memória e não mexe no arquivo do `SAVE`. A política padrão é `noeviction`. Com `--max-memory` e `--eviction allkeys-lru`, a chave menos usada sai para caber a escrita; uma chave que sozinha passa do teto é recusada e o valor antigo fica.

## 7. Snapshot (1 min)

```text
SAVE /tmp/aula.mrdb
```

Encerrar o servidor com Ctrl+C e subir de novo:

```bash
./build/mini-redis-server --bind 127.0.0.1 --port 6379 --snapshot /tmp/aula.mrdb
```

`GET nome` volta. Dizer que um crash antes do `SAVE` perde tudo desde o último arquivo: não há durabilidade por comando. Trocar o arquivo por lixo e tentar subir de novo: o processo sai e não escuta. Um arquivo inválido não substitui um banco que já estava certo.

## 8. Benchmark e fechamento (1 min)

Com o servidor no ar, em outro terminal:

```bash
./build/mini-redis-benchmark --port 6379 --requests 10000 --clients 4 --command MIX --get-percent 80 --keyspace 1000 --warmup 100
```

O relatório traz ops/s, p50, p95 e p99. Warmup não entra. Não há pipeline, então o número é RTT local com um mutex global. A medição de Release e a comparação entre 1000 e 100000 chaves estão em `docs/benchmark.md`.

Fechar com o que foi feito à mão: hash, parser, framing, pool, TTL, LRU, tipos e snapshot. O que ficou de fora: RESP completo, replicação, cluster, Lua e durabilidade a cada comando.
