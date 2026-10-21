# MiniRedis — Implementation Plan

> **Status:** Especificação técnica para implementação incremental  
> **Linguagem:** C17 (sem C++)  
> **Plataforma-alvo:** Linux/Fedora, sockets POSIX  
> **Build:** CMake + GCC/Clang  
> **Objetivo:** Construir um servidor de dados *in-memory* inspirado no Redis, com estruturas de dados implementadas em C, interface TCP, cache, concorrência, persistência e benchmarks.

---

## 0. Instruções para o agente de implementação (Codex)

Implemente o projeto por fases, na ordem apresentada. **Não tente implementar todos os recursos de uma vez.** Para cada fase:

1. Inspecione o repositório existente e preserve arquivos e decisões já tomadas.
2. Escreva os testes indicados e a implementação correspondente.
3. Compile com warnings rígidos; execute testes e sanitizers pertinentes.
4. Atualize `README.md`, documentação do protocolo e o checklist desta especificação.
5. Apresente ao final o resumo das alterações, comandos executados, resultados dos testes e pendências.
6. Não alegue sucesso de testes que não foram executados.
7. Não introduza C++, Redis, SQLite, bibliotecas de banco de dados ou frameworks externos para implementar o núcleo.

**Ordem de prioridade:** correção > segurança de memória > integridade dos dados > simplicidade > desempenho > funcionalidades extras.

**Limites:** não adicionar replicação, cluster, Lua, HTTP REST, dashboard web, criptografia/TLS ou compatibilidade RESP completa sem requisito explícito posterior.

**Definição do MVP acadêmico:** (i) Hash Table própria, (ii) armazenamento em memória, (iii) mini-linguagem `PING/SET/GET/DEL/EXISTS`, (iv) servidor socket TCP e cliente CLI separados, (v) testes unitários e integração, (vi) demonstração multi-cliente no mínimo sequencial. Concluir esse MVP **antes** das fases avançadas.

---

## 1. Contexto e escopo

### 1.1 Requisitos do desafio

- Construir software semelhante ao Redis **em C**.
- Servir como datastore/cache **em memória** usando estruturas de dados.
- Criar mini-linguagem para buscas e operações.
- Implementar servidor socket TCP e clientes.
- Permitir demonstração individual do sistema e das estruturas de dados.

> O enunciado menciona `network.h`: **não é um header padrão C/POSIX**. Caso o professor tenha disponibilizado uma biblioteca com esse nome, verificar e adaptar. Do contrário, **criar `include/network/network.h` próprio** para encapsular `socket`, `bind`, `listen`, `accept`, `recv`, `send` e `close` em Linux. Não afirmar que o POSIX exige `<network.h>`.

### 1.2 Entregáveis

1. Binário `mini-redis-server` e `mini-redis-cli`.
2. Binário de benchmark `mini-redis-benchmark` (fase avançada).
3. Biblioteca interna de estruturas de dados e API de storage.
4. Configuração de servidor por argumentos e/ou arquivo `config/redis.conf` simples.
5. Testes unitários, integração e concorrência; documentação e roteiro de demonstração.
6. Evidências reproduzíveis de desempenho; sem prometer desempenho equivalente ao Redis real.

### 1.3 Não objetivos

- Compatibilidade binária/protocolar completa com Redis/RESP.
- Alta disponibilidade, distribuição, failover ou replicação.
- Persistência transacional com durabilidade garantida para cada comando.
- Suporte nativo a Windows.
- Exposição segura à internet pública: este é um servidor **educacional**, para `127.0.0.1` por padrão.

---

## 2. Arquitetura

```text
mini-redis-cli        mini-redis-benchmark       clientes TCP
      |                         |                       |
      +-------------------------+-----------------------+
                                | TCP (127.0.0.1:6379)
                     +----------v-----------+
                     | TCP Server / I/O     |
                     | connection lifecycle |
                     +----------+-----------+
                                | request lines
                     +----------v-----------+
                     | Parser / Dispatcher  |
                     | syntax / types /     |
                     | response encoding    |
                     +----------+-----------+
                                |
              +-----------------v-----------------+
              | Thread-safe Datastore API         |
              | lock ownership + key operations   |
              +-----------+------------+----------+
                          |            |
                    +-----v------+ +---v-------------+
                    | Hash Table | | Cache TTL + LRU |
                    | + Values   | | Eviction        |
                    +-----+------+ +-----------------+
                          |
                    +-----v-------------------------+
                    | Snapshot / Metrics (advanced) |
                    +-------------------------------+
```

### 2.1 Regras de dependência

- `network` **não** manipula estruturas internas do storage; somente interpreta buffers e chama dispatcher.
- `commands` depende da API pública de `datastore`, não do layout interno da tabela hash.
- `datastore` concentra sincronização, TTL, LRU e contadores; chamadas públicas são thread-safe na fase de concorrência.
- `snapshot` usa uma interface controlada do datastore para serializar/restaurar; nunca acessa nós depois de liberar locks.
- Nenhum componente armazena ponteiros de buffers de conexão após retornar do parsing sem fazer cópia.
- Protocolo, persistência e armazenamento devem usar comprimentos explícitos para dados; não presumir `\0` em valores binários.

### 2.2 Modelo de concorrência planejado

- **MVP:** servidor com `accept()` e atendimento sequencial ou poll com uma conexão por vez, sem threads.
- **Avançado:** pool fixo de threads e fila limitada de conexões; cada worker atende conexões completas. Documentar que conexões ociosas podem ocupar workers e configurar timeout de leitura. Não criar uma thread ilimitada por cliente.
- Inicialmente um **mutex único do datastore** para garantir consistência, inclusive `INCR`, `EXPIRE`, LRU e snapshots; otimizar granularidade só se benchmarks justificarem.
- A rede nunca segura o mutex do datastore enquanto espera `recv`/`send`.
- Operações de snapshot: capturar cópia consistente sob lock, liberar lock e realizar I/O no disco fora dele; ou documentar bloqueio breve do snapshot simples. Evitar guardar ponteiros para entradas após unlock.

---

## 3. Convenções de C e segurança

- C17, headers `.h` com *include guards*, `static` para funções privadas.
- Preferir `size_t` para tamanhos, `uint64_t` para contadores, `int64_t` para inteiros e tempos monotônicos em milissegundos.
- API uniforme de status: `MR_OK`, `MR_ERR_NOMEM`, `MR_ERR_NOT_FOUND`, `MR_ERR_TYPE`, `MR_ERR_INVALID`, `MR_ERR_LIMIT`, `MR_ERR_IO`, `MR_ERR_CORRUPT`.
- Toda função que aloca documenta quem é responsável por chamar `free`.
- Não retornar ponteiros mutáveis para storage interno: resultados são copiados ou consumidos sob lock.
- Verificar overflow em `count * sizeof(T)`, concatenar buffers apenas com bounds, checar retorno de `malloc/calloc/realloc`.
- `realloc`: atribuir a ponteiro temporário e só substituir após sucesso.
- Não utilizar `strcpy`, `strcat`, `sprintf`, `gets`; evitar `atoi`; converter números com `strtoll` e validação de `errno/endptr`.
- Usar `send` em loop para escrita parcial e tratar `EINTR`/`EAGAIN` quando aplicável; prevenir término por SIGPIPE (`MSG_NOSIGNAL` em Linux, ou tratamento equivalente).
- Tratar `recv==0` como desconexão e liberar cliente/recursos; definir limites máximos.
- Configuração padrão: bind em `127.0.0.1`, porta `6379` configurável; negar `0.0.0.0` sem opção explícita.
- Builds debug: `-Wall -Wextra -Wpedantic -Wconversion -Wshadow` com adaptação pontual para warnings legítimos. Sanitizers ASan/UBSan em build de teste, TSan em build separado quando disponível.
- Testar Linux x86_64; não assumir que `sizeof(long)` == 8.

---

## 4. Modelo de dados

### 4.1 Chaves e valores

- Chaves: strings UTF-8 opacas (sem normalização), sem `NUL`, tamanho `1..256` bytes no protocolo textual.
- Valores: strings como bytes de comprimento explícito; tamanho máximo default **1 MiB**.
- Tipos avançados: `STRING`, `INTEGER` e `LIST` de strings.
- Namespace global único (sem DBs numerados no escopo).
- `SET` sobrescreve chave existente e **remove TTL anterior**, conforme política documentada.
- `DEL` retorna `1` quando removeu, `0` caso contrário.
- Operações em chaves expiradas as tratam como ausentes, mesmo antes da coleta ativa.

### 4.2 Estruturas propostas

```c
typedef enum {
    MR_VALUE_STRING = 1,
    MR_VALUE_INTEGER = 2,
    MR_VALUE_LIST = 3
} mr_value_type;

typedef struct {
    unsigned char *data;
    size_t length;
} mr_bytes;

typedef struct mr_list mr_list;

typedef struct {
    mr_value_type type;
    union {
        mr_bytes string;
        int64_t integer;
        mr_list *list;
    } as;
} mr_value;

typedef struct mr_entry {
    char *key;
    size_t key_length;
    mr_value value;
    int64_t expires_at_ms; /* -1 sem TTL; timestamp wall-clock para persistência */
    struct mr_entry *bucket_next;
    struct mr_entry *lru_prev;
    struct mr_entry *lru_next;
} mr_entry;

typedef struct {
    mr_entry **buckets;
    size_t bucket_count;
    size_t count;
    mr_entry *lru_head; /* menos recentemente utilizada */
    mr_entry *lru_tail; /* mais recentemente utilizada */
} mr_hash_table;
```

**Detalhe temporal:** TTL em runtime deverá utilizar preferencialmente **clock monotônico**; snapshots registram expiração absoluta em UTC (*wall clock*) para recuperação entre reinícios. Modelar explicitamente essa conversão no módulo cache e evitar que uma mudança de relógio do sistema quebre o TTL em execução. A estrutura acima é ilustrativa; a representação final pode manter ambos os timestamps necessários.

### 4.3 Hash Table manual

- Hash de bytes: FNV-1a 64-bit (fácil de demonstrar, **não criptográfico**).
- Buckets por encadeamento separado (*separate chaining*) usando `bucket_next`.
- Tamanho inicial sugerido: 64 buckets.
- Ao exceder load factor `0.75`, expandir, por exemplo, para 2× buckets, com verificações de overflow.
- Inserção, busca e remoção: **O(1) esperado**, **O(n) no pior caso** (colisões); rehash O(n).
- Hash não criptográfico não oferece resistência a DoS por colisões; não expor serviço a redes não confiáveis.
- Testar colisões artificiais, remoção em início/meio/fim do bucket e falha de alocação durante rehash.

### 4.4 Listas

- Lista duplamente encadeada com nós de bytes (`data`, `length`, `prev`, `next`).
- `LPUSH`, `RPUSH`, `LPOP`, `RPOP`: O(1) exceto custo da cópia dos bytes.
- `LRANGE`: O(n) no pior caso e limite de elementos retornados para não exceder resposta máxima.
- Tipos devem ser imutáveis sob comandos incompatíveis, salvo `SET` sobrescrevendo valor.

---

## 5. Contratos de módulos e funções

> Assinaturas propostas: ajuste nomes quando necessário, mas preserve propriedade de memória e semântica descritas.

### 5.1 `core/hashtable.h`

```c
typedef struct mr_hash_table mr_hash_table;
typedef struct mr_entry mr_entry;

mr_status mr_ht_init(mr_hash_table *ht, size_t initial_buckets);
void mr_ht_destroy(mr_hash_table *ht);
mr_entry *mr_ht_find(mr_hash_table *ht, const char *key, size_t key_len);
mr_status mr_ht_insert(mr_hash_table *ht, mr_entry *owned_entry);
mr_entry *mr_ht_remove(mr_hash_table *ht, const char *key, size_t key_len);
size_t mr_ht_count(const mr_hash_table *ht);
```

Contrato: `insert` toma posse de `owned_entry` **somente em sucesso**; `remove` transfere posse ao chamador; `find` retorna ponteiro emprestado válido enquanto nenhum escritor modifica a tabela, sob lock do datastore na fase concorrente.

### 5.2 `core/value.h`

```c
mr_status mr_value_init_string(mr_value *out, const void *data, size_t len);
void mr_value_destroy(mr_value *value);
mr_status mr_value_clone(mr_value *out, const mr_value *source);
```

Implementar `integer`/`list` na fase 6; clonagem deve ser profunda.

### 5.3 `core/datastore.h`

```c
typedef struct mr_datastore mr_datastore;
mr_status mr_store_init(mr_datastore *db, size_t max_memory_bytes);
void mr_store_destroy(mr_datastore *db);
mr_status mr_store_set(mr_datastore *db, const char *key, size_t key_len,
                       const void *value, size_t value_len);
mr_status mr_store_get_copy(mr_datastore *db, const char *key, size_t key_len,
                            mr_bytes *out);
mr_status mr_store_del(mr_datastore *db, const char *key, size_t key_len,
                       bool *was_removed);
mr_status mr_store_exists(mr_datastore *db, const char *key, size_t key_len,
                          bool *exists);
void mr_bytes_free(mr_bytes *bytes);
```

`get_copy` entrega memória de propriedade do chamador, liberada com `mr_bytes_free`. `destroy` deve permitir encerramento ordenado após finalizar todas as operações de workers.

### 5.4 `commands/parser.h` e `commands/executor.h`

```c
typedef struct mr_command mr_command;
typedef struct mr_response mr_response;
mr_status mr_parse_command(const char *line, size_t length, mr_command *out);
void mr_command_destroy(mr_command *cmd);
mr_status mr_execute_command(mr_datastore *db, const mr_command *cmd,
                             mr_response *out);
void mr_response_destroy(mr_response *response);
```

`mr_parse_command` deve suportar whitespace, argumentos entre aspas e escapes `\\`, `\"`, `\n`, `\r`, `\t`; retornar erros de parsing sem derrubar o processo. API assume linha **sem** `\n` final.

### 5.5 `network/network.h` e `network/server.h`

```c
typedef struct mr_server mr_server;
typedef struct {
    const char *bind_address;
    uint16_t port;
    size_t max_clients;
    size_t worker_threads;
    size_t max_line_bytes;
} mr_server_config;

mr_status mr_server_init(mr_server *server, const mr_server_config *cfg,
                         mr_datastore *db);
mr_status mr_server_run(mr_server *server);
void mr_server_request_stop(mr_server *server);
void mr_server_destroy(mr_server *server);
```

Separar a API de baixo nível de socket (`network.h`) da orquestração do servidor; usar `SO_REUSEADDR`; timeout e shutdown ordenado. Se não for possível assegurar thread-safety de `request_stop`, restringi-lo ao thread principal e usar flag `sig_atomic_t` apenas no handler de sinal.

### 5.6 `cache/ttl.h`, `cache/lru.h`

- TTL com `EXPIRE`, `TTL`, `PERSIST` e expiração *lazy* sempre ligada.
- Coleta ativa opcional por varredura incremental com orçamento de tempo, ou heap mínimo com invalidação segura de eventos obsoletos.
- LRU por lista duplamente encadeada atualizada em acessos bem-sucedidos a chaves; especificar se `EXISTS` também conta como acesso (padrão: **sim**).
- Política de eviction configurável `noeviction` (padrão) ou `allkeys-lru`.
- Orçamento de memória contabiliza pelo menos chaves, valores, entradas, buckets e nós de listas. Documentar que é **estimativa interna**, não RSS exato.
- Se um item for maior que o limite, retornar erro sem destruir dados anteriores; mutações devem preservar consistência em falha.

### 5.7 `persistence/snapshot.h`

```c
mr_status mr_snapshot_save(mr_datastore *db, const char *path);
mr_status mr_snapshot_load(mr_datastore *db, const char *path);
```

- Arquivo com magic `MRDB`, versão, número de registros, pares `len+bytes`, tipo, TTL absoluto e checksum.
- Campos numéricos codificados explicitamente em little-endian; não serializar structs C diretamente.
- Validar tamanhos antes de alocar; recusar arquivos truncados, corrompidos, excessivamente grandes ou com versão incompatível.
- `save`: gravar em arquivo temporário no mesmo diretório, `fflush`/`fsync` quando possível, `rename` atômico; documentar limitações.
- `load`: carregar em datastore temporário e só efetivar substituição após validação completa, sem deixar estado parcial em caso de erro.
- Não restaurar chaves já expiradas.

---

## 6. Protocolo textual TCP v1

### 6.1 Transporte

- TCP IPv4 loopback por padrão, porta 6379.
- **Um comando por linha**, delimitado por `\n` (`\r\n` aceito); a conexão permanece aberta para comandos subsequentes.
- `recv()` não corresponde a uma mensagem inteira: acumular bytes até o delimitador, processar múltiplas linhas recebidas de uma só vez.
- Máximo da linha: **1 MiB + 4 KiB**; ao exceder, retornar erro de tamanho e fechar conexão de forma controlada (simplifica recuperação de framing).
- Máximo de resposta: **4 MiB**, salvo alteração explícita e documentada.
- Valores v1 são textuais (UTF-8 aceito como bytes), argumentos entre aspas, escapes. **Não prometer suporte a bytes arbitrários com `\0` pelo protocolo v1**, apesar de o engine manter comprimentos explícitos internamente.
- Comandos case-insensitive; nomes de chaves e valores case-sensitive.

### 6.2 Formato das respostas

Especificar protocolo de respostas *line-oriented*, com framing que permita ler strings/listas com segurança:

```text
+OK\r\n                     # status
+PONG\r\n                   # status
:1\r\n                      # integer
$5\r\nPedro\r\n             # string de 5 bytes
$-1\r\n                     # nil
-ERR message\r\n            # erro
*2\r\n$5\r\nitem1\r\n$5\r\nitem2\r\n  # array de strings
```

Esse subconjunto é **inspirado no RESP2**, mas não declara compatibilidade integral com Redis. A CLI deve fazer o parsing desse framing, nunca depender de um único `recv` para uma resposta.

### 6.3 Exemplos e semântica

| Comando | Resultado | Nota |
|---|---|---|
| `PING` | `+PONG` | health check |
| `SET nome "Pedro"` | `+OK` | sobrescreve e limpa TTL |
| `GET nome` | `$5...` | se ausente: `$-1` |
| `DEL nome` | `:1` ou `:0` | número removido |
| `EXISTS nome` | `:1` ou `:0` | presença |
| `INCR visitas` | `:1` etc. | cria integer em 0 se ausente; erro em string não inteira |
| `LPUSH fila "A"` | `:1` | tamanho da lista |
| `LRANGE fila 0 -1` | `*N ...` | índice negativo da cauda |
| `EXPIRE nome 60` | `:1` | segundos; `<=0` remove imediatamente |
| `TTL nome` | `:-2` ausente, `:-1` sem prazo, ou segundos restantes | arredondar e documentar |
| `PERSIST nome` | `:1` se removeu TTL | caso contrário `:0` |
| `DBSIZE` | `:N` | somente chaves ainda válidas |
| `KEYS *` | `*N ...` | somente wildcard `*` no escopo; não pattern matching completo |
| `FLUSHALL` | `+OK` | apenas banco único |
| `SAVE` | `+OK` / `-ERR` | snapshot síncrono |
| `INFO` | `$N ...` | pares chave=valor textuais |

**Semântica de inteiros:** `INCR/DECR` não devem transbordar int64; retornar erro no limite. Conversão de tipo é proibida implicitamente, exceto criação da chave ausente como `INTEGER`.

**Segurança:** os comandos `FLUSHALL` e `SAVE` são locais e educacionais; não disponibilizar o servidor em rede pública sem autenticação e outras proteções.

---

## 7. Estrutura de pastas

```text
mini-redis/
├── CMakeLists.txt
├── README.md
├── LICENSE
├── .gitignore
├── config/
│   └── redis.conf
├── include/
│   ├── common/
│   │   ├── status.h
│   │   └── bytes.h
│   ├── core/
│   │   ├── hashtable.h
│   │   ├── datastore.h
│   │   ├── value.h
│   │   └── list.h
│   ├── commands/
│   │   ├── parser.h
│   │   └── executor.h
│   ├── network/
│   │   ├── network.h
│   │   ├── server.h
│   │   └── protocol.h
│   ├── cache/
│   │   ├── ttl.h
│   │   └── lru.h
│   ├── persistence/
│   │   └── snapshot.h
│   └── monitoring/
│       └── metrics.h
├── src/
│   ├── common/
│   ├── core/
│   ├── commands/
│   ├── network/
│   ├── cache/
│   ├── persistence/
│   ├── monitoring/
│   └── main.c
├── client/
│   └── main.c
├── benchmark/
│   └── main.c
├── tests/
│   ├── test_hashtable.c
│   ├── test_datastore.c
│   ├── test_parser.c
│   ├── test_cache.c
│   ├── test_snapshot.c
│   ├── test_concurrency.c
│   └── integration_tcp.py
└── docs/
    ├── architecture.md
    ├── protocol.md
    ├── benchmark.md
    └── demo.md
```

### 7.1 CMake

- `CMAKE_C_STANDARD 17`, `CMAKE_C_STANDARD_REQUIRED ON`.
- Targets: `mini_redis_core` (biblioteca), `mini-redis-server`, `mini-redis-cli`, `mini-redis-benchmark`, `mini-redis-tests`.
- `find_package(Threads REQUIRED)` para pthreads na fase avançada.
- `enable_testing()` + CTest; opção `MR_ENABLE_SANITIZERS` para debug.
- `RelWithDebInfo` para benchmark, sanitizers desabilitados durante medição de desempenho.

---

## 8. Roadmap, dependências e aceite

### Fase 0 — Fundação e ferramentas

- [x] Criar repositório, diretórios, CMake e `.gitignore`.
- [x] Configurar GCC/Clang, CTest e warnings.
- [x] Criar `status.h`, alocação defensiva e logger básico.
- [x] Documentar instruções de build no Fedora.

**Aceite:** `cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug && cmake --build build && ctest --test-dir build --output-on-failure` termina com sucesso (mesmo que a suíte inicial seja mínima).

### Fase 1 — Hash Table própria

- [x] Hash FNV-1a 64-bit e buckets por encadeamento.
- [x] Inserir/consultar/atualizar/remover chave.
- [x] Rehash automático load factor >0.75.
- [x] Liberação completa dos objetos; testes de colisões e rehash.

**Aceite:** 100 mil chaves de teste, verificadas após expansão e remoção; sem invalid reads/leaks nos testes com ASan/Valgrind quando disponível.

### Fase 2 — Datastore + comandos MVP

- [x] Implementar `mr_value` do tipo STRING.
- [x] Implementar API de datastore e os comandos `PING`, `SET`, `GET`, `DEL`, `EXISTS`.
- [x] Parser textual com quotes/escapes e respostas com framing.
- [x] Testar chaves inexistentes, string vazia, aspas, limites, falhas de memória e operações repetidas.

**Aceite:** dispatcher executa operações localmente por testes, sem necessidade de networking.

### Fase 3 — Servidor TCP + cliente (MVP completo)

- [x] Criar `network.h` interno para sockets POSIX.
- [x] Servidor `127.0.0.1:6379` e CLI TCP separada.
- [x] Tratamento de comandos fragmentados, múltiplos comandos, escrita parcial, desconexão e SIGPIPE.
- [x] Configurar shutdown por SIGINT/SIGTERM fora do signal handler.
- [x] Testes de integração com Python (somente para testar, produto continua em C).

**Aceite:** terminal A inicia servidor, terminais B e C conectam e verificam que dados inseridos por um cliente podem ser recuperados pelo outro. Sucesso com clientes sequenciais é suficiente neste marco.

### Fase 4 — Concorrência

- [x] Adicionar pool fixo de workers com fila limitada.
- [x] Mutex de datastore, política consistente de locks e timeout de sockets.
- [x] Teste de múltiplos clientes com `INCR` (ativado após fase 6 ou usar SET/GET/DEL com invariantes verificáveis).
- [x] Garantir encerramento limpo sem race de destruição.

**Aceite:** dezenas de clientes simultâneos não causam crash, deadlock ou corrupção; testes TSan quando o ambiente permitir.

### Fase 5 — TTL e cache LRU

- [x] `EXPIRE`, `TTL`, `PERSIST`, lazy expiration e limpeza ativa incremental (opcional).
- [x] Lista duplamente encadeada LRU com O(1) para atualizar acesso/remoção.
- [x] Políticas `noeviction` e `allkeys-lru`.
- [x] Medição estimada de memória, limite, eviction e métricas.

**Aceite:** valores expiram corretamente; LRU remove o item menos recentemente usado; erro de memória deixa datastore consistente.

### Fase 6 — Tipos de dados

- [x] `INTEGER` com `INCR/DECR`, tratamento de overflow e tipo incorreto.
- [x] `LIST` com `LPUSH/RPUSH/LPOP/RPOP/LRANGE`.
- [x] Destruição/clonagem profundas, comportamento com TTL, LRU e overwrite.

**Aceite:** testes de listas vazias, índices negativos, operações entre tipos e liberações sem leaks.

### Fase 7 — Snapshots

- [ ] Definir formato versionado, endianness e checksum.
- [ ] Implementar `SAVE` e carregamento no boot, com arquivo temporário e rename.
- [ ] Validar tamanhos, corrupção, incompatibilidade de versão e chaves expiradas.
- [ ] Documentar que snapshots **não** asseguram durabilidade por operação.

**Aceite:** inserir 1000 registros, salvar, reiniciar e comparar todos os valores válidos; arquivo inválido não substitui estado correto.

### Fase 8 — Benchmark, observabilidade e apresentação

- [ ] `INFO` e `STATS`, métricas e contadores coerentes.
- [ ] Benchmark em C com mix configurável GET/SET, clientes simultâneos e warmup.
- [ ] Capturar throughput, p50/p95/p99 em diferentes tamanhos de dataset.
- [ ] Documentar máquina, build, configurações, limitação do benchmark e metodologia.
- [ ] Criar roteiro `docs/demo.md` com fluxo completo de 5–10 minutos.

**Aceite:** benchmark gera resultados reproduzíveis e relatório claro; demo demonstra requisitos acadêmicos e ao menos três diferenciais.

---

## 9. Matriz de testes obrigatórios

| Área | Casos mínimos |
|---|---|
| Hash | inserção, busca, sobrescrita, exclusão, colisões, rehash, chave vazia e limites |
| Memória | falha de alocação injetada, cleanup de erro, ASan/UBSan, zero leaks alcançáveis |
| Parser | comandos incompletos, escapes, aspas malformadas, excesso de argumentos e case-insensitive |
| TCP | divisão de comando em 3 `send`s, pipeline de vários comandos, desconexão, envio parcial e cliente lento |
| Tipos | string vazia, int64 mínimo/máximo, listas vazias, tipo incompatível |
| TTL | valor ausente, expiração imediata, ttl sem prazo, overwrite remove TTL, recuperação após restart |
| LRU | promoção no GET, remoção de head/tail, eviction sob limite e chave maior que orçamento |
| Concorrência | múltiplos escritores, INCR atômico, acesso com expiração simultânea, shutdown com conexões abertas |
| Snapshot | round-trip, arquivo truncado, checksum inválido, tamanhos maliciosos, rollback na falha |
| Benchmark | warmup, número de requests, validação de respostas, erros explícitos |

### 9.1 Métricas de qualidade

- Testes unitários e integração determinísticos.
- **Sem warnings não justificados** no compilador escolhido.
- Sem erros de memória nos cenários cobertos por ASan/UBSan.
- Sem races detectadas por TSan nos testes suportados (não é prova matemática de ausência de races).
- Nenhuma falha conhecida que corrompa a tabela ou cause desalocação dupla.
- Cobertura de testes medida e relatada, sem prometer percentual arbitrário.

---

## 10. Comandos de build e execução esperados

```bash
# debug + testes
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DMR_ENABLE_SANITIZERS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure

# servidor (quando implementado)
./build/mini-redis-server --bind 127.0.0.1 --port 6379

# outro terminal
./build/mini-redis-cli --host 127.0.0.1 --port 6379

# benchmark (fase 8, build release separado)
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --parallel
./build-release/mini-redis-benchmark --requests 100000 --clients 10 --command GET
```

Esses são **comandos-alvo**, não evidência de que o projeto já existe/compila.

### 10.1 Exemplo de configuração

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

O parser de configuração deve rejeitar opções inválidas com mensagens claras; CLI pode sobrescrever configurações do arquivo. Criar `data/` em runtime somente quando snapshots forem habilitados.

---

## 11. Roteiro de demonstração para o professor

1. Mostrar arquitetura, repositório e `struct` da tabela hash (explicar colisões, load factor e rehash).
2. Compilar com CMake e executar testes rápidos.
3. Iniciar servidor TCP; conectar duas CLIs.
4. Executar `SET` em um cliente e `GET` no outro, depois `DEL`, `EXISTS`.
5. Demonstrar TTL com expiração real e `TTL` antes/depois.
6. Mostrar `INCR` e operações de listas.
7. Mostrar política LRU ou métricas de cache, ressaltando diferenças em relação ao Redis real.
8. Salvar snapshot, reiniciar e recuperar dados, se implementado.
9. Executar benchmark breve, relatar throughput e limitações.
10. Encerrar explicando o que foi feito manualmente, a segurança de memória e os principais trade-offs.

---

## 12. Riscos e mitigação

| Risco | Estratégia |
|---|---|
| Escopo excessivo | Congelar MVP nas fases 1–3 antes de avançar |
| Falhas de memória | ownership explícito, sanitizer, testes de erro de alocação |
| Bugs no framing TCP | buffers incrementais e testes de fragmentação/pipelining |
| Race/deadlock | lock global primeiro, ordem de locks documentada, TSan |
| LRU e TTL inconsistentes | manter update e remoção no mesmo lock do datastore |
| Snapshot corrompido | formato versionado, limites, checksum, escrita temporária |
| Métricas enganosas | metodologia clara e distinção memória estimada/RSS |
| `network.h` ambíguo | confirmar biblioteca do professor; senão wrapper próprio |

---

## 13. Definição de pronto (DoD)

- [ ] Requisitos obrigatórios do professor demonstráveis em terminal.
- [ ] Codebase em C17 com separação de responsabilidades.
- [ ] Hash Table manual com explicação de complexidade e colisões.
- [ ] Cliente e servidor TCP separados; protocolo documentado.
- [ ] Tratamento de erros de alocação, parsing e rede.
- [ ] Testes executados e resultados registrados.
- [ ] README com passos exatos e comandos de demonstração.
- [ ] Funcionalidades avançadas identificadas explicitamente como implementadas, parciais ou futuras.
- [ ] Limitações de segurança e de durabilidade documentadas.

---

## 14. Primeiro prompt operacional para Codex

> Leia integralmente `IMPLEMENTATION_PLAN.md`. Implemente **apenas as Fases 0 e 1**, em C17: estrutura CMake, convenções de código, status de erro e Hash Table manual FNV-1a com separate chaining, redimensionamento, inserção/busca/remoção, testes de colisão e de rehash. Não implemente networking, parser, cache nem persistência nesta execução. Execute o build e os testes, corrija os problemas encontrados e informe o que ficou pendente. Preserve a API e os contratos de propriedade de memória definidos no plano, justificando mudanças necessárias.

**Evolução recomendada:** liberar uma fase por vez para o agente, revisando testes e arquitetura antes da próxima.
