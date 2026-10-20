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
| `EXISTS chave` | `:1` ou `:0` |

`INCR`, listas, TTL e `SAVE` ficam para as fases seguintes. Vários clientes podem estar conectados ao mesmo tempo. O pool é fixo (`--workers`, padrão 4) e a fila de conexões também (`--max-clients`, padrão 128). Um cliente ocioso segura um worker, não o processo inteiro.
