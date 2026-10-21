# Benchmark

O `mini-redis-benchmark` é um cliente. Ele não sobe o servidor. Cada pedido espera a resposta inteira antes do próximo: não há pipeline. O tempo de uma amostra é o RTT visto pelo cliente, do `send` até o framing completo. Warmup e a carga inicial ficam de fora do ops/s e dos percentis.

Antes de medir, uma conexão grava `k0000000` … até o `--keyspace`. O valor é uma sequência de `x` do tamanho `--value-size`. `GET` só conta se o bulk voltar com esse mesmo tamanho e conteúdo. `SET` só conta se a resposta for `+OK`. Qualquer outra resposta encerra a medição com erro e código 1.

`--command` aceita `GET`, `SET` ou `MIX`. Em `MIX`, `--get-percent` é a fração de `GET` (o resto é `SET`). `--clients` abre um socket por cliente, no máximo 64. `--warmup` é repartido entre os clientes e não entra no relatório.

O percentil usa a posição `(n * p + 99) / 100 - 1` depois de ordenar as amostras. `p50`, `p95` e `p99` saem em microssegundos. `ops_per_sec` é `requests / tempo de parede` do trecho medido, incluindo a criação das threads.

## O que o número não é

- Não é o Redis, nem o RESP, nem um benchmark com pipeline.
- O datastore inteiro usa um mutex. `GET` e `SET` ainda passam por um segundo lock curto só para somar `commands`, depois que a resposta já foi montada.
- O teto de memória e o LRU não entram nesta medição: o servidor estava sem `--max-memory`.
- Um keyspace de 1000 ou de 100000 chaves de 8 bytes cabe em cache. A tabela e o mutex dominam; os dois tamanhos ficaram no mesmo patamar. Isso não prevê o custo de um valor grande ou de um conjunto que não caiba na cache.
- Ops/s e percentis mudam de uma execução para outra. O que se repete é o procedimento e a ordem de grandeza, com `errors=0`.

## Máquina e build

Uma execução em 21 de outubro de 2026:

| Item | Valor |
|---|---|
| Sistema | Linux 7.2.11-200.fc44.x86_64 |
| CPU | Intel Core i5-13420H, 8 núcleos, 12 threads, até 4600 MHz |
| RAM | MemTotal 16058572 kB |
| Compilador | GCC 16.2.1 |
| Build | `Release`, `-DMR_ENABLE_SANITIZERS=OFF` |
| Servidor | `127.0.0.1:19221`, `--workers 4`, `--max-clients 128`, sem teto de memória |

```bash
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release -DMR_ENABLE_SANITIZERS=OFF
cmake --build build-release --parallel
./build-release/mini-redis-server --bind 127.0.0.1 --port 6379 --workers 4
./build-release/mini-redis-benchmark --port 6379 --requests 100000 --clients 10 --command GET --keyspace 1000 --value-size 8 --warmup 1000
```

AddressSanitizer e ThreadSanitizer ficaram desligados de propósito: eles mudam o tempo. Nesta máquina as bibliotecas deles não estavam instaladas.

## Resultado desta execução

100000 pedidos medidos, 10 clientes, valor de 8 bytes, warmup de 1000, `errors=0`.

| Comando | Keyspace | ops/s | p50 | p95 | p99 | parede |
|---|---:|---:|---:|---:|---:|---:|
| GET | 1000 | 321035 | 8 µs | 15 µs | 21 µs | 311 ms |
| GET | 100000 | 322468 | 9 µs | 16 µs | 22 µs | 310 ms |
| MIX 80% GET | 1000 | 306510 | 10 µs | 17 µs | 22 µs | 326 ms |

O salto de 1000 para 100000 chaves não mudou o resultado de forma visível. O custo está no RTT local, no parse e no mutex, não no tamanho desse conjunto.
