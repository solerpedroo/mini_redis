# Protocolo textual v1 (subconjunto da fase 2)

Um comando por linha, sem o `\n` final. O parser também trata espaço, tab, `\r` e `\n` como separadores. Ainda não há soquete: o executor roda em processo, chamado pelos testes.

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

`INCR`, listas, TTL, `SAVE` e o servidor TCP ficam para as fases seguintes.
