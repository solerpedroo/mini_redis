# Protocolo textual v1

TCP IPv4, por padrão `127.0.0.1:6379`. Um comando por linha, terminado em `\n` (`\r\n` também vale). A conexão fica aberta para o próximo comando. O servidor lê até o delimitador: um `recv` pode trazer um pedaço de linha ou várias linhas.

Linha maior que o teto (padrão 1 MiB + 4 KiB, configurável com `--max-line`) gera `-ERR line too long` e a conexão fecha. Cliente ocioso por 30 segundos também é desconectado: ele ocupa um worker do pool até esse prazo.

`0.0.0.0` só é aceito com `--public`. Este servidor é educacional.

O parser trata espaço, tab, `\r` e `\n` como separadores.

O nome do comando ignora maiúsculas e minúsculas. Chave e valor não ignoram.

## Argumentos

- Tokens separados por whitespace.
- Aspas duplas guardam espaços: `SET nome "Ana Maria"`.
- Escapes, com ou sem aspas: `\\` `\"` `\n` `\r` `\t`.
- Escape desconhecido ou aspas sem fechar devolvem erro e não executam nada.
- No máximo 16 argumentos por linha. A linha em si não passa de 1 MiB + 4 KiB.

Chave: 1 a 256 bytes, sem `\0`. Valor: 0 a 1 MiB.

## Respostas

Inspiradas no RESP2. Não são o protocolo completo do Redis.

```text
+PONG\r\n
+OK\r\n
:1\r\n
$5\r\nPedro\r\n
$0\r\n\r\n
$-1\r\n
-ERR unknown command\r\n
```

## Comandos desta fase

| Comando | Resposta |
|---|---|
| `PING` | `+PONG` |
| `SET chave valor` | `+OK`. Substitui o valor anterior. |
| `GET chave` | bulk string, ou `$-1` se a chave não existe |
| `DEL chave` | `:1` se removeu, `:0` se não existia |
| `EXISTS chave` | `:1` ou `:0`. Chave viva sobe na LRU |
| `EXPIRE chave segundos` | `:1` se a chave existia. `segundos <= 0` apaga na hora. Ausente: `:0` |
| `TTL chave` | `:-2` ausente ou expirada, `:-1` sem prazo, ou segundos restantes arredondados para baixo. Entre 1 e 999 ms ainda vivos a resposta é `:0` |
| `PERSIST chave` | `:1` se havia prazo e ele foi removido. Caso contrário `:0` |
| `INCR chave` / `DECR chave` | o inteiro novo. Chave ausente nasce em 0 e recebe +1 ou -1. String ou lista: `-ERR wrong type`. Estouro de int64: `-ERR limit exceeded`, o valor não muda |
| `LPUSH` / `RPUSH chave valor` | tamanho da lista. Um elemento por comando. Cabeça é a esquerda |
| `LPOP` / `RPOP chave` | o elemento, ou `$-1` se a lista está vazia ou a chave não existe. A lista vazia continua existindo |
| `LRANGE chave início fim` | array `*N`. Índice negativo conta da cauda (`-1` é o último). Intervalo vazio é `*0`. No máximo 1024 elementos |
| `SAVE` | `+OK`. Grava no caminho passado em `--snapshot` |
| `SAVE caminho` | `+OK`. Grava nesse arquivo. Caminho vazio ou longo demais: `-ERR invalid path` |
| `INFO` / `STATS` | bulk com linhas `chave=valor`. Os dois comandos devolvem o mesmo relatório |
| `DBSIZE` | `:N`, só chaves ainda vivas. Chave expirada que ainda estava na tabela é apagada nessa consulta |
| `KEYS *` | array com as chaves vivas. A ordem é a dos buckets. Outro padrão: `-ERR pattern must be *`. Acima de 10000 chaves: `-ERR limit exceeded`, sem lista parcial |
| `FLUSHALL` | `+OK`. Apaga as chaves da memória. Não apaga o arquivo de snapshot nem zera `commands`, `hits` ou `misses` |

`GET` em inteiro ou lista devolve `-ERR wrong type`. `SET` troca o tipo, apaga o TTL e destrói o valor anterior. `INCR` e os comandos de lista não apagam o TTL. O prazo em execução usa relógio monotônico, não o relógio de parede. Chave expirada responde como se não existisse.

`SAVE` sem argumento exige `--snapshot`. Sem esse caminho a resposta é `-ERR no snapshot path`. Falha de disco é `-ERR io error`. O arquivo não torna cada comando durável: só entra o que estava na memória na hora do `SAVE`. Um crash antes disso perde o resto. Chave já vencida no relógio de parede não é restaurada. Arquivo truncado, com versão diferente ou com checksum errado não substitui o banco; na subida, esse arquivo faz o processo sair. A ordem LRU não é persistida.

`INFO` e `STATS` listam `keys`, `used_bytes`, `max_memory_bytes`, `estimate_bytes`, `expired_keys`, `evicted_keys`, `policy`, `commands`, `hits` e `misses`. `used_bytes` é a soma de chaves e valores. `estimate_bytes` soma também entradas, buckets e nós de lista; não é o RSS. `hits` conta `GET` de string viva. `misses` conta `GET` de chave ausente ou expirada. `GET` em tipo errado não entra em nenhum dos dois. `commands` sobe depois que a resposta foi montada, então o próprio `INFO` não aparece no número que ele mostra.

Vários clientes podem estar conectados ao mesmo tempo. O pool é fixo (`--workers`, padrão 4) e a fila de conexões também (`--max-clients`, padrão 128). Um cliente ocioso segura um worker, não o processo inteiro. `--max-memory` limita a soma dos tamanhos de chaves e valores (`0` desliga). `--eviction` aceita `noeviction` (padrão) ou `allkeys-lru`.
