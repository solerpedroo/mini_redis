# MiniRedis

Servidor de dados em memória, escrito em C17, para Linux. Guarda strings, inteiros e listas, atende vários clientes por TCP e pode gravar o conteúdo num arquivo. A tabela hash, o parser, o protocolo e o controle de memória são próprios. O desenho segue ideias do Redis. O protocolo e os binários são outros: um cliente Redis não fala com este servidor.

O processo escuta em `127.0.0.1:6379`. Essa escolha é de propósito. Não há autenticação nem TLS. Para escutar em `0.0.0.0` é preciso passar `--public`.

## O que ele guarda

| Tipo | Comandos | Comportamento |
|---|---|---|
| String | `SET`, `GET`, `DEL`, `EXISTS` | A chave tem de 1 a 256 bytes, sem `\0` no meio. O valor vai de 0 a 1 MiB. `SET` substitui o valor e apaga o prazo. |
| Inteiro de 64 bits | `INCR`, `DECR` | Chave ausente nasce em 0. String e lista não são convertidas. Estouro devolve erro e deixa o valor como estava. |
| Lista | `LPUSH`, `RPUSH`, `LPOP`, `RPOP`, `LRANGE` | A cabeça é o índice 0. Índice negativo conta da cauda. Cada comando mexe em um elemento. Lista vazia continua existindo. `LRANGE` devolve no máximo 1024 elementos. |

`GET` numa chave inteira ou numa lista devolve erro de tipo. Não há conversão implícita.

## Prazo e memória

`EXPIRE` grava um prazo em segundos. `TTL` informa o que resta. `PERSIST` remove o prazo. O relógio usado em execução é o monotônico: mudar a hora do sistema não encolhe nem estica um prazo já marcado. Chave vencida responde como se não existisse e é liberada na leitura.

`--max-memory` limita a soma dos tamanhos das chaves e dos valores. Zero desliga o teto. Esse número não é o RSS do processo. A estimativa mostrada por `INFO` soma, além disso, as entradas da tabela, os buckets e os nós das listas.

Com `noeviction`, a escrita que não cabe é recusada e o valor antigo permanece. Com `allkeys-lru`, o servidor remove as chaves menos usadas até a nova caber. A chave que está sendo atualizada não entra nessa remoção. `GET` e `EXISTS` de uma chave viva sobem ela na lista de uso recente. Uma chave que, sozinha, já passa do teto é recusada sem apagar as outras.

## Persistência

`SAVE` grava um snapshot. O formato é binário, little-endian, com magic `MRDB`, versão 1 e CRC-32. A gravação vai para um arquivo temporário no mesmo diretório e só então o nome final é trocado.

`--snapshot ARQUIVO` carrega esse arquivo na subida, se ele existir, e passa a ser o caminho do `SAVE` sem argumento. Arquivo ausente começa com o banco vazio. Arquivo truncado, de outra versão ou com checksum errado faz o processo sair sem escutar. Com o servidor já no ar, um arquivo inválido não substitui o banco que está na memória.

O snapshot não torna cada comando durável. Entra no arquivo só o que estava na memória na hora do `SAVE`. Uma queda antes disso perde o restante. Chave já vencida no relógio de parede não volta. A ordem de uso recente também não é gravada. O prazo, na execução, continua monotônico. No arquivo ele vira milissegundos UTC.

`FLUSHALL` apaga as chaves da memória e deixa o arquivo em disco como está.

## Vários clientes

O servidor usa um pool fixo de workers. O padrão é 4, com teto de 64. A thread principal só aceita conexões e as coloca numa fila. O tamanho da fila é `--max-clients`, padrão 128, teto 1024. Cada worker atende a sessão inteira e depois fecha o socket.

Um cliente parado ocupa um worker até o timeout de leitura, de 30 segundos. Ele não derruba o processo. `SIGINT` e `SIGTERM` pedem o encerramento. Os workers terminam antes de o servidor liberar o banco.

Os dados ficam atrás de um único mutex. A leitura e a escrita na rede acontecem fora dele. Dois clientes podem usar a mesma chave ao mesmo tempo.

## Protocolo

Uma linha por comando, terminada em `\n`. `\r\n` também vale. O nome do comando ignora maiúsculas e minúsculas. Chave e valor não ignoram. Aspas duplas guardam espaços. Os escapes aceitos são `\\`, `\"`, `\n`, `\r` e `\t`. No máximo 16 argumentos por linha. A linha passa de 1 MiB + 4 KiB só se `--max-line` aumentar esse teto. Linha maior fecha a conexão.

As respostas seguem um framing parecido com o RESP2:

```text
+OK\r\n
+PONG\r\n
:1\r\n
$5\r\nPedro\r\n
$-1\r\n
-ERR unknown command\r\n
*2\r\n$1\r\nb\r\n$1\r\na\r\n
```

| Comando | Resultado |
|---|---|
| `PING` | `+PONG` |
| `SET chave valor` | `+OK` |
| `GET chave` | o valor, ou nil se a chave não existe |
| `DEL chave` | `:1` se removeu, `:0` se não existia |
| `EXISTS chave` | `:1` ou `:0` |
| `EXPIRE chave segundos` | `:1` se a chave existia. Zero ou negativo apaga na hora |
| `TTL chave` | `:-2` ausente, `:-1` sem prazo, ou os segundos que restam |
| `PERSIST chave` | `:1` só quando havia um prazo e ele foi removido |
| `INCR` / `DECR chave` | o inteiro novo |
| `LPUSH` / `RPUSH chave valor` | o tamanho da lista |
| `LPOP` / `RPOP chave` | o elemento, ou nil se a lista está vazia |
| `LRANGE chave início fim` | array. Intervalo vazio é um array de tamanho 0 |
| `SAVE` | grava no caminho configurado |
| `SAVE caminho` | grava nesse arquivo |
| `INFO` / `STATS` | o mesmo relatório, em linhas `chave=valor` |
| `DBSIZE` | quantas chaves ainda estão vivas |
| `KEYS *` | os nomes dessas chaves. Outro padrão é recusado. Acima de 10000 chaves a lista não é devolvida |
| `FLUSHALL` | apaga a memória |

`INFO` lista `keys`, `used_bytes`, `max_memory_bytes`, `estimate_bytes`, `expired_keys`, `evicted_keys`, `policy`, `commands`, `hits` e `misses`. `hits` conta `GET` de string viva. `misses` conta chave ausente ou já expirada. O próprio `INFO` não entra no `commands` que ele mostra, porque o contador sobe depois que o texto foi montado.

`DBSIZE` e `KEYS` também liberam chaves vencidas que ainda estavam na tabela. A ordem de `KEYS` é a ordem interna dos buckets.

## Compilar

É preciso GCC, CMake e Make. Em Fedora:

```bash
sudo dnf install gcc cmake make
```

Build de desenvolvimento e testes:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DMR_ENABLE_SANITIZERS=OFF
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

O compilador usa `-Wall -Wextra -Wpedantic -Wconversion -Wshadow`. AddressSanitizer e UndefinedBehaviorSanitizer entram com `-DMR_ENABLE_SANITIZERS=ON` e pedem `libasan` e `libubsan`. ThreadSanitizer vai num build separado, com `libtsan`, e não combina com o AddressSanitizer:

```bash
cmake -S . -B build-tsan -DCMAKE_BUILD_TYPE=Debug -DMR_ENABLE_SANITIZERS=OFF -DMR_ENABLE_TSAN=ON
cmake --build build-tsan --parallel
ctest --test-dir build-tsan --output-on-failure
```

Para medir tempo, use Release e deixe os sanitizers desligados. Eles alteram o resultado.

```bash
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release -DMR_ENABLE_SANITIZERS=OFF
cmake --build build-release --parallel
```

## Executar

```bash
./build/mini-redis-server --bind 127.0.0.1 --port 6379 --workers 4 --max-clients 128
./build/mini-redis-cli --host 127.0.0.1 --port 6379
```

No prompt: `SET nome Pedro`, `GET nome`, `INFO`, `quit`. Outro `mini-redis-cli` pode usar a mesma porta ao mesmo tempo. Um comando avulso também funciona:

```bash
./build/mini-redis-cli --port 6379 PING
```

| Opção | Efeito |
|---|---|
| `--bind` | endereço IPv4. Padrão `127.0.0.1` |
| `--port` | porta. Padrão `6379` |
| `--public` | permite `0.0.0.0` |
| `--workers` | tamanho do pool. Padrão 4 |
| `--max-clients` | tamanho da fila. Padrão 128 |
| `--max-memory` | teto em bytes. `0` desliga |
| `--eviction` | `noeviction` ou `allkeys-lru` |
| `--max-line` | tamanho máximo de uma linha |
| `--snapshot` | carrega o arquivo se ele existir e define o caminho do `SAVE` |
| `--config` | lê um arquivo `chave=valor` antes de aplicar o resto da linha de comando |

A linha de comando cobre o arquivo. `--config config/redis.conf --max-memory 0` usa o arquivo e, em seguida, desliga o teto que o exemplo define.

O exemplo traz estes campos:

```ini
bind=127.0.0.1
port=6379
max_clients=128
worker_threads=4
max_line_bytes=1052672
max_memory_bytes=67108864
eviction_policy=noeviction
snapshot_path=./data/dump.mrdb
load_snapshot_on_start=false
```

Linha vazia e comentário com `#` são ignorados. Chave desconhecida ou valor inválido recusa o arquivo inteiro. `load_snapshot_on_start=true` exige `snapshot_path`. Quando há um caminho, o servidor cria só o diretório pai imediato, como `./data` para `./data/dump.mrdb`. Sem `--config` e sem `--snapshot`, o processo sobe com banco vazio, sem teto e sem arquivo.

`0.0.0.0` no arquivo continua exigindo `--public`.

## Benchmark

`mini-redis-benchmark` é um cliente. O servidor precisa já estar no ar. Cada pedido espera a resposta antes do próximo. Não há pipeline. O tempo medido é o da ida e volta, visto pelo cliente. A carga inicial das chaves e o warmup ficam de fora do relatório.

```bash
./build-release/mini-redis-server --bind 127.0.0.1 --port 6379 --workers 4
./build-release/mini-redis-benchmark --port 6379 --requests 100000 --clients 10 --command GET --keyspace 1000 --value-size 8 --warmup 1000
```

`--command` aceita `GET`, `SET` ou `MIX`. Em `MIX`, `--get-percent` é a fração de leituras. O restante é escrita. `GET` só conta se o valor voltar igual ao que foi gravado. `SET` só conta se a resposta for `+OK`. Qualquer outra resposta encerra a medição com erro.

A saída traz `ops_per_sec`, `p50_us`, `p95_us` e `p99_us`. O percentil é a posição da amostra ordenada. O número muda de uma execução para outra. O que se espera repetir é `errors=0` e a mesma ordem de grandeza.

Esse resultado descreve um servidor com um mutex global, um comando por vez e clientes no mesmo computador. Ele não descreve o Redis, nem um conjunto grande o bastante para sair da cache, nem uma rede real.

## Testes

O `ctest` roda a suíte em C e os testes de integração em Python. Os de integração sobem o servidor em portas locais, exercitam fragmentação de linha, concorrência, snapshot e um benchmark curto, e encerram o processo com `SIGTERM`.

Uma medição de desempenho usa o build Release. Os sanitizers ficam desligados nessa medição.
