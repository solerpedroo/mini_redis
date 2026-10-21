#define _GNU_SOURCE

#include "common/log.h"
#include "core/datastore.h"
#include "network/server.h"
#include "persistence/snapshot.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>

static void on_stop(int signo)
{
    (void)signo;
    /* Só a flag. Log e close ficam no laço principal. */
    mr_server_request_stop(NULL);
}

static int install_signals(void)
{
    struct sigaction action;

    memset(&action, 0, sizeof action);
    action.sa_handler = on_stop;
    if (sigaction(SIGINT, &action, NULL) != 0 || sigaction(SIGTERM, &action, NULL) != 0) {
        return -1;
    }
    action.sa_handler = SIG_IGN;
    if (sigaction(SIGPIPE, &action, NULL) != 0) {
        return -1;
    }
    return 0;
}

static void usage(void)
{
    fprintf(stderr,
            "uso: mini-redis-server [--bind 127.0.0.1] [--port 6379]\n"
            "                       [--workers 4] [--max-clients 128]\n"
            "                       [--max-memory BYTES] [--eviction noeviction]\n"
            "                       [--snapshot ARQUIVO] [--max-line BYTES] [--public]\n"
            "\n"
            "Escuta em 127.0.0.1 por padrao. --public permite 0.0.0.0.\n"
            "--max-memory 0 desliga o teto. --eviction aceita noeviction\n"
            "ou allkeys-lru. --snapshot carrega o arquivo se ele existir.\n"
            "Esse caminho tambem vale para o SAVE sem argumento.\n"
            "SIGINT ou SIGTERM encerra.\n");
}

static int parse_port(const char *text, uint16_t *port)
{
    char *end = NULL;
    long value;

    errno = 0;
    value = strtol(text, &end, 10);
    if (end == text || *end != '\0' || errno == ERANGE || value < 1 || value > 65535) {
        return -1;
    }
    *port = (uint16_t)value;
    return 0;
}

static int parse_size(const char *text, size_t *out)
{
    char *end = NULL;
    unsigned long long value;

    errno = 0;
    value = strtoull(text, &end, 10);
    if (end == text || *end != '\0' || errno == ERANGE || value > (unsigned long long)SIZE_MAX) {
        return -1;
    }
    *out = (size_t)value;
    return 0;
}

int main(int argc, char **argv)
{
    mr_server_config cfg;
    mr_datastore db = {0};
    mr_server server = {0};
    const char *bind_address = "127.0.0.1";
    uint16_t port = 6379;
    size_t max_line = 0;
    size_t workers = 4;
    size_t max_clients = 128;
    size_t max_memory = 0;
    mr_evict_policy policy = MR_EVICT_NOEVICTION;
    const char *snapshot_path = NULL;
    int allow_public = 0;
    int i;
    mr_status status;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0) {
            usage();
            return 0;
        }
        if (strcmp(argv[i], "--public") == 0) {
            allow_public = 1;
            continue;
        }
        if (strcmp(argv[i], "--bind") == 0 || strcmp(argv[i], "--port") == 0 ||
            strcmp(argv[i], "--max-line") == 0 || strcmp(argv[i], "--workers") == 0 ||
            strcmp(argv[i], "--max-clients") == 0 || strcmp(argv[i], "--max-memory") == 0 ||
            strcmp(argv[i], "--eviction") == 0 || strcmp(argv[i], "--snapshot") == 0) {
            if (i + 1 >= argc) {
                usage();
                return 1;
            }
            if (strcmp(argv[i], "--bind") == 0) {
                bind_address = argv[++i];
            } else if (strcmp(argv[i], "--port") == 0) {
                if (parse_port(argv[++i], &port) != 0) {
                    fprintf(stderr, "porta invalida\n");
                    return 1;
                }
            } else if (strcmp(argv[i], "--max-line") == 0) {
                if (parse_size(argv[++i], &max_line) != 0) {
                    fprintf(stderr, "max-line invalido\n");
                    return 1;
                }
            } else if (strcmp(argv[i], "--workers") == 0) {
                if (parse_size(argv[++i], &workers) != 0 || workers == 0) {
                    fprintf(stderr, "workers invalido\n");
                    return 1;
                }
            } else if (strcmp(argv[i], "--max-clients") == 0) {
                if (parse_size(argv[++i], &max_clients) != 0 || max_clients == 0) {
                    fprintf(stderr, "max-clients invalido\n");
                    return 1;
                }
            } else if (strcmp(argv[i], "--max-memory") == 0) {
                if (parse_size(argv[++i], &max_memory) != 0) {
                    fprintf(stderr, "max-memory invalido\n");
                    return 1;
                }
            } else if (strcmp(argv[i], "--snapshot") == 0) {
                snapshot_path = argv[++i];
            } else if (strcmp(argv[++i], "noeviction") == 0) {
                policy = MR_EVICT_NOEVICTION;
            } else if (strcmp(argv[i], "allkeys-lru") == 0) {
                policy = MR_EVICT_ALLKEYS_LRU;
            } else {
                fprintf(stderr, "eviction invalida\n");
                return 1;
            }
            continue;
        }
        fprintf(stderr, "opcao desconhecida: %s\n", argv[i]);
        usage();
        return 1;
    }

    if (install_signals() != 0) {
        mr_log(MR_LOG_ERROR, "nao foi possivel instalar os sinais");
        return 1;
    }

    memset(&cfg, 0, sizeof cfg);
    cfg.bind_address = bind_address;
    cfg.port = port;
    cfg.max_clients = max_clients;
    cfg.worker_threads = workers;
    cfg.max_line_bytes = max_line;
    cfg.allow_public = allow_public;

    status = mr_store_init(&db, max_memory);
    if (status != MR_OK) {
        mr_log(MR_LOG_ERROR, "datastore: %s", mr_status_string(status));
        return 1;
    }
    status = mr_store_set_policy(&db, policy);
    if (status != MR_OK) {
        mr_store_destroy(&db);
        mr_log(MR_LOG_ERROR, "eviction: %s", mr_status_string(status));
        return 1;
    }
    if (snapshot_path != NULL) {
        status = mr_snapshot_set_default_path(snapshot_path);
        if (status != MR_OK) {
            mr_store_destroy(&db);
            mr_log(MR_LOG_ERROR, "snapshot: caminho invalido");
            return 1;
        }
        status = mr_snapshot_load(&db, snapshot_path);
        if (status == MR_ERR_NOT_FOUND) {
            mr_log(MR_LOG_INFO, "snapshot ausente, banco vazio");
        } else if (status != MR_OK) {
            mr_store_destroy(&db);
            mr_log(MR_LOG_ERROR, "snapshot: %s", mr_status_string(status));
            return 1;
        }
    }
    status = mr_server_init(&server, &cfg, &db);
    if (status != MR_OK) {
        mr_store_destroy(&db);
        return 1;
    }

    status = mr_server_run(&server);
    mr_server_destroy(&server);
    mr_store_destroy(&db);
    return status == MR_OK ? 0 : 1;
}
