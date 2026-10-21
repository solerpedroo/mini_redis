#define _POSIX_C_SOURCE 200809L

#include "network/network.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/*
 * Mede um comando por vez, sem pipeline. O tempo é o RTT visto pelo
 * cliente, do send até a resposta inteira. Warmup e a carga inicial
 * ficam de fora. Cada cliente tem o próprio socket.
 */

#define MR_BENCH_CLIENTS_MAX 64u
#define MR_BENCH_REQUESTS_MAX 2000000u
#define MR_BENCH_KEYSPACE_MAX 1000000u
#define MR_BENCH_VALUE_MAX 4096u
#define MR_BENCH_BUF 8192u

enum mr_bench_cmd { MR_BENCH_GET = 0, MR_BENCH_SET = 1, MR_BENCH_MIX = 2 };

typedef struct mr_bench_worker {
    const char *host;
    uint16_t port;
    size_t requests;
    size_t warmup;
    size_t keyspace;
    size_t value_len;
    const char *value;
    int command;
    unsigned get_percent;
    unsigned rng;
    uint64_t *samples;
    size_t done;
    int failed;
    char error[160];
} mr_bench_worker;

static void usage(void)
{
    fprintf(stderr,
            "uso: mini-redis-benchmark [--host 127.0.0.1] [--port 6379]\n"
            "                          --requests N [--clients 1] [--command GET]\n"
            "                          [--get-percent 50] [--keyspace 1000]\n"
            "                          [--value-size 8] [--warmup 0]\n"
            "\n"
            "--command aceita GET, SET ou MIX. MIX usa --get-percent (o resto\n"
            "e SET). As chaves k0000000.. sao gravadas antes do warmup.\n"
            "Warmup e a carga inicial nao entram no percentil nem no ops/s.\n");
}

static int parse_ull(const char *text, unsigned long long *out)
{
    char *end = NULL;
    unsigned long long value;

    errno = 0;
    value = strtoull(text, &end, 10);
    if (end == text || *end != '\0' || errno == ERANGE) {
        return -1;
    }
    *out = value;
    return 0;
}

static int parse_port(const char *text, uint16_t *port)
{
    unsigned long long value;

    if (parse_ull(text, &value) != 0 || value < 1 || value > 65535) {
        return -1;
    }
    *port = (uint16_t)value;
    return 0;
}

static uint64_t now_ns(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int find_crlf(const unsigned char *buf, size_t len, size_t *at)
{
    size_t i;

    for (i = 0; i + 1 < len; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n') {
            *at = i;
            return 1;
        }
    }
    return 0;
}

static int take_reply(const unsigned char *buf, size_t len, int expect_set, const char *value,
                      size_t value_len, size_t *used)
{
    size_t crlf = 0;
    size_t header;
    size_t body;
    unsigned long long bulk = 0;
    size_t i;

    *used = 0;
    if (!find_crlf(buf, len, &crlf)) {
        return 0;
    }
    if (buf[0] == '-') {
        return -1;
    }
    if (expect_set) {
        if (crlf == 3 && memcmp(buf, "+OK\r\n", 5) == 0) {
            *used = 5;
            return 1;
        }
        return -1;
    }
    if (buf[0] != '$' || crlf < 2) {
        return -1;
    }
    for (i = 1; i < crlf; i++) {
        if (buf[i] < '0' || buf[i] > '9') {
            return -1;
        }
        bulk = bulk * 10u + (unsigned long long)(buf[i] - '0');
        if (bulk > MR_BENCH_VALUE_MAX) {
            return -1;
        }
    }
    if (bulk != (unsigned long long)value_len) {
        return -1;
    }
    header = crlf + 2;
    body = header + value_len;
    if (len < body + 2) {
        return 0;
    }
    if (buf[body] != '\r' || buf[body + 1] != '\n') {
        return -1;
    }
    if (value_len > 0 && memcmp(buf + header, value, value_len) != 0) {
        return -1;
    }
    *used = body + 2;
    return 1;
}

static int exchange(int fd, const char *line, size_t line_len, int expect_set, const char *value,
                    size_t value_len)
{
    unsigned char buf[MR_BENCH_BUF];
    size_t len = 0;

    if (mr_socket_send_all(fd, line, line_len) != MR_OK) {
        return -1;
    }
    for (;;) {
        size_t used = 0;
        size_t nread = 0;
        int ready = take_reply(buf, len, expect_set, value, value_len, &used);
        mr_io_event event;

        if (ready < 0) {
            return -1;
        }
        if (ready > 0) {
            return used == len ? 0 : -1;
        }
        if (len == sizeof buf) {
            return -1;
        }
        event = mr_socket_recv(fd, buf + len, sizeof buf - len, &nread);
        if (event == MR_IO_INTERRUPTED) {
            continue;
        }
        if (event != MR_IO_DATA) {
            return -1;
        }
        len += nread;
    }
}

static int one_request(int fd, mr_bench_worker *worker, size_t seq, int record)
{
    char line[MR_BENCH_VALUE_MAX + 64];
    unsigned do_get;
    size_t key_index;
    int wrote;
    int expect_set;
    uint64_t start;
    int rc;

    if (worker->command == MR_BENCH_GET) {
        do_get = 1;
    } else if (worker->command == MR_BENCH_SET) {
        do_get = 0;
    } else {
        worker->rng = worker->rng * 1664525u + 1013904223u;
        do_get = (worker->rng % 100u) < worker->get_percent;
    }
    key_index = (seq + worker->rng) % worker->keyspace;
    if (do_get) {
        wrote = snprintf(line, sizeof line, "GET k%07zu\n", key_index);
        expect_set = 0;
    } else {
        wrote = snprintf(line, sizeof line, "SET k%07zu \"%s\"\n", key_index, worker->value);
        expect_set = 1;
    }
    if (wrote < 0 || (size_t)wrote >= sizeof line) {
        return -1;
    }
    start = now_ns();
    rc = exchange(fd, line, (size_t)wrote, expect_set, worker->value, worker->value_len);
    if (rc != 0) {
        return -1;
    }
    if (record) {
        uint64_t end = now_ns();
        worker->samples[worker->done] = end >= start ? end - start : 0;
        worker->done++;
    }
    return 0;
}

static void *worker_main(void *arg)
{
    mr_bench_worker *worker = arg;
    int fd = -1;
    size_t i;

    if (mr_tcp_connect(worker->host, worker->port, &fd) != MR_OK) {
        snprintf(worker->error, sizeof worker->error, "nao conectou em %s:%u", worker->host,
                 (unsigned)worker->port);
        worker->failed = 1;
        return NULL;
    }
    if (mr_socket_set_timeouts(fd, 10000, 10000) != MR_OK) {
        snprintf(worker->error, sizeof worker->error, "timeout do socket");
        worker->failed = 1;
        mr_socket_close(fd);
        return NULL;
    }
    for (i = 0; i < worker->warmup; i++) {
        if (one_request(fd, worker, i, 0) != 0) {
            snprintf(worker->error, sizeof worker->error, "falha no warmup");
            worker->failed = 1;
            mr_socket_close(fd);
            return NULL;
        }
    }
    for (i = 0; i < worker->requests; i++) {
        if (one_request(fd, worker, worker->warmup + i, 1) != 0) {
            snprintf(worker->error, sizeof worker->error, "resposta inesperada na medicao");
            worker->failed = 1;
            mr_socket_close(fd);
            return NULL;
        }
    }
    mr_socket_close(fd);
    return NULL;
}

static int preload(const char *host, uint16_t port, size_t keyspace, const char *value, size_t value_len)
{
    int fd = -1;
    size_t i;

    if (mr_tcp_connect(host, port, &fd) != MR_OK) {
        fprintf(stderr, "nao conectou para carregar as chaves\n");
        return -1;
    }
    if (mr_socket_set_timeouts(fd, 10000, 10000) != MR_OK) {
        mr_socket_close(fd);
        fprintf(stderr, "timeout do socket\n");
        return -1;
    }
    for (i = 0; i < keyspace; i++) {
        char line[MR_BENCH_VALUE_MAX + 64];
        int wrote = snprintf(line, sizeof line, "SET k%07zu \"%s\"\n", i, value);

        if (wrote < 0 || (size_t)wrote >= sizeof line ||
            exchange(fd, line, (size_t)wrote, 1, value, value_len) != 0) {
            mr_socket_close(fd);
            fprintf(stderr, "falha ao gravar k%07zu\n", i);
            return -1;
        }
    }
    mr_socket_close(fd);
    return 0;
}

static int cmp_u64(const void *left, const void *right)
{
    uint64_t a = *(const uint64_t *)left;
    uint64_t b = *(const uint64_t *)right;

    if (a < b) {
        return -1;
    }
    if (a > b) {
        return 1;
    }
    return 0;
}

static uint64_t percentile(uint64_t *samples, size_t count, unsigned pct)
{
    size_t index;

    if (count == 0) {
        return 0;
    }
    index = (count * (size_t)pct + 99u) / 100u;
    if (index == 0) {
        index = 1;
    }
    index--;
    if (index >= count) {
        index = count - 1;
    }
    return samples[index];
}

static size_t share_of(size_t total, size_t clients, size_t index)
{
    size_t base = total / clients;
    size_t extra = total % clients;

    return base + (index < extra ? 1u : 0u);
}

int main(int argc, char **argv)
{
    const char *host = "127.0.0.1";
    uint16_t port = 6379;
    unsigned long long requests = 1000;
    unsigned long long clients = 1;
    unsigned long long keyspace = 1000;
    unsigned long long value_size = 8;
    unsigned long long warmup = 0;
    unsigned long long get_percent = 50;
    int command = MR_BENCH_GET;
    char *value = NULL;
    uint64_t *samples = NULL;
    mr_bench_worker workers[MR_BENCH_CLIENTS_MAX];
    pthread_t threads[MR_BENCH_CLIENTS_MAX];
    size_t started = 0;
    size_t offset = 0;
    size_t done = 0;
    size_t i;
    int failed = 0;
    uint64_t start;
    uint64_t elapsed;
    unsigned effective_percent;
    const char *command_name;

    for (i = 1; (int)i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0) {
            usage();
            return 0;
        }
        if (i + 1 >= (size_t)argc) {
            usage();
            return 2;
        }
        if (strcmp(argv[i], "--host") == 0) {
            host = argv[++i];
        } else if (strcmp(argv[i], "--port") == 0) {
            if (parse_port(argv[++i], &port) != 0) {
                fprintf(stderr, "porta invalida\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--requests") == 0) {
            if (parse_ull(argv[++i], &requests) != 0 || requests < 1 ||
                requests > MR_BENCH_REQUESTS_MAX) {
                fprintf(stderr, "requests invalido\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--clients") == 0) {
            if (parse_ull(argv[++i], &clients) != 0 || clients < 1 || clients > MR_BENCH_CLIENTS_MAX) {
                fprintf(stderr, "clients invalido\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--keyspace") == 0) {
            if (parse_ull(argv[++i], &keyspace) != 0 || keyspace < 1 ||
                keyspace > MR_BENCH_KEYSPACE_MAX) {
                fprintf(stderr, "keyspace invalido\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--value-size") == 0) {
            if (parse_ull(argv[++i], &value_size) != 0 || value_size > MR_BENCH_VALUE_MAX) {
                fprintf(stderr, "value-size invalido\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--warmup") == 0) {
            if (parse_ull(argv[++i], &warmup) != 0 || warmup > MR_BENCH_REQUESTS_MAX) {
                fprintf(stderr, "warmup invalido\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--get-percent") == 0) {
            if (parse_ull(argv[++i], &get_percent) != 0 || get_percent > 100) {
                fprintf(stderr, "get-percent invalido\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--command") == 0) {
            i++;
            if (strcmp(argv[i], "GET") == 0) {
                command = MR_BENCH_GET;
            } else if (strcmp(argv[i], "SET") == 0) {
                command = MR_BENCH_SET;
            } else if (strcmp(argv[i], "MIX") == 0) {
                command = MR_BENCH_MIX;
            } else {
                fprintf(stderr, "command invalido\n");
                return 2;
            }
        } else {
            fprintf(stderr, "opcao desconhecida: %s\n", argv[i]);
            usage();
            return 2;
        }
    }
    if (command == MR_BENCH_GET) {
        effective_percent = 100;
        command_name = "GET";
    } else if (command == MR_BENCH_SET) {
        effective_percent = 0;
        command_name = "SET";
    } else {
        effective_percent = (unsigned)get_percent;
        command_name = "MIX";
    }

    value = malloc((size_t)value_size + 1u);
    samples = calloc((size_t)requests, sizeof(*samples));
    if (value == NULL || samples == NULL) {
        fprintf(stderr, "sem memoria para as amostras\n");
        free(value);
        free(samples);
        return 1;
    }
    memset(value, 'x', (size_t)value_size);
    value[value_size] = '\0';

    if (preload(host, port, (size_t)keyspace, value, (size_t)value_size) != 0) {
        free(value);
        free(samples);
        return 1;
    }

    memset(workers, 0, sizeof workers);
    for (i = 0; i < (size_t)clients; i++) {
        workers[i].host = host;
        workers[i].port = port;
        workers[i].requests = share_of((size_t)requests, (size_t)clients, i);
        workers[i].warmup = share_of((size_t)warmup, (size_t)clients, i);
        workers[i].keyspace = (size_t)keyspace;
        workers[i].value_len = (size_t)value_size;
        workers[i].value = value;
        workers[i].command = command;
        workers[i].get_percent = effective_percent;
        workers[i].rng = 0x9E3779B9u * (unsigned)(i + 1u);
        workers[i].samples = samples + offset;
        offset += workers[i].requests;
    }

    start = now_ns();
    for (started = 0; started < (size_t)clients; started++) {
        if (pthread_create(&threads[started], NULL, worker_main, &workers[started]) != 0) {
            fprintf(stderr, "nao criou o cliente %zu\n", started);
            failed = 1;
            break;
        }
    }
    for (i = 0; i < started; i++) {
        pthread_join(threads[i], NULL);
        if (workers[i].failed) {
            fprintf(stderr, "cliente %zu: %s\n", i, workers[i].error);
            failed = 1;
        }
        done += workers[i].done;
    }
    elapsed = now_ns() - start;

    if (failed || done != (size_t)requests) {
        fprintf(stderr, "medicao incompleta: %zu de %llu\n", done, requests);
        free(value);
        free(samples);
        return 1;
    }

    qsort(samples, done, sizeof(*samples), cmp_u64);
    if (elapsed == 0) {
        elapsed = 1;
    }
    printf("requests=%llu\n", requests);
    printf("clients=%llu\n", clients);
    printf("command=%s\n", command_name);
    printf("get_percent=%u\n", effective_percent);
    printf("keyspace=%llu\n", keyspace);
    printf("value_size=%llu\n", value_size);
    printf("warmup=%llu\n", warmup);
    printf("errors=0\n");
    printf("elapsed_ms=%llu\n", (unsigned long long)(elapsed / 1000000ull));
    printf("ops_per_sec=%llu\n", (unsigned long long)((requests * 1000000000ull) / elapsed));
    printf("p50_us=%llu\n", (unsigned long long)(percentile(samples, done, 50) / 1000ull));
    printf("p95_us=%llu\n", (unsigned long long)(percentile(samples, done, 95) / 1000ull));
    printf("p99_us=%llu\n", (unsigned long long)(percentile(samples, done, 99) / 1000ull));
    free(value);
    free(samples);
    return 0;
}
