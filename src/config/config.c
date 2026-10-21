#define _POSIX_C_SOURCE 200809L

#include "config/config.h"

#include "commands/parser.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define MR_CONFIG_LINE_MAX 1024u
#define MR_CONFIG_WORKERS_MAX 64u
#define MR_CONFIG_CLIENTS_MAX 1024u

void mr_config_set_defaults(mr_file_config *cfg)
{
    if (cfg == NULL) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    memcpy(cfg->bind_address, "127.0.0.1", 10);
    cfg->port = 6379;
    cfg->max_clients = 128;
    cfg->worker_threads = 4;
    cfg->eviction = MR_EVICT_NOEVICTION;
}

static char *trim(char *text)
{
    char *end;
    size_t len;

    while (*text == ' ' || *text == '\t' || *text == '\r') {
        text++;
    }
    len = strlen(text);
    end = text + len;
    while (end > text && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) {
        end--;
    }
    *end = '\0';
    return text;
}

static int parse_u64(const char *text, unsigned long long *out)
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

static int apply_pair(mr_file_config *cfg, const char *key, const char *value, int line_no, const char *path)
{
    unsigned long long number = 0;

    if (strcmp(key, "bind") == 0) {
        size_t len = strlen(value);
        if (len == 0 || len >= MR_CONFIG_BIND_MAX) {
            fprintf(stderr, "config %s:%d: bind invalido\n", path, line_no);
            return -1;
        }
        memcpy(cfg->bind_address, value, len + 1);
        return 0;
    }
    if (strcmp(key, "port") == 0) {
        if (parse_u64(value, &number) != 0 || number < 1 || number > 65535) {
            fprintf(stderr, "config %s:%d: porta invalida\n", path, line_no);
            return -1;
        }
        cfg->port = (uint16_t)number;
        return 0;
    }
    if (strcmp(key, "max_clients") == 0) {
        if (parse_u64(value, &number) != 0 || number < 1 || number > MR_CONFIG_CLIENTS_MAX) {
            fprintf(stderr, "config %s:%d: max_clients invalido\n", path, line_no);
            return -1;
        }
        cfg->max_clients = (size_t)number;
        return 0;
    }
    if (strcmp(key, "worker_threads") == 0) {
        if (parse_u64(value, &number) != 0 || number < 1 || number > MR_CONFIG_WORKERS_MAX) {
            fprintf(stderr, "config %s:%d: worker_threads invalido\n", path, line_no);
            return -1;
        }
        cfg->worker_threads = (size_t)number;
        return 0;
    }
    if (strcmp(key, "max_line_bytes") == 0) {
        if (parse_u64(value, &number) != 0 || number > (unsigned long long)MR_LINE_MAX_BYTES ||
            (number != 0 && number < 64)) {
            fprintf(stderr, "config %s:%d: max_line_bytes invalido\n", path, line_no);
            return -1;
        }
        cfg->max_line_bytes = (size_t)number;
        return 0;
    }
    if (strcmp(key, "max_memory_bytes") == 0) {
        if (parse_u64(value, &number) != 0 || number > (unsigned long long)SIZE_MAX) {
            fprintf(stderr, "config %s:%d: max_memory_bytes invalido\n", path, line_no);
            return -1;
        }
        cfg->max_memory_bytes = (size_t)number;
        return 0;
    }
    if (strcmp(key, "eviction_policy") == 0) {
        if (strcmp(value, "noeviction") == 0) {
            cfg->eviction = MR_EVICT_NOEVICTION;
            return 0;
        }
        if (strcmp(value, "allkeys-lru") == 0) {
            cfg->eviction = MR_EVICT_ALLKEYS_LRU;
            return 0;
        }
        fprintf(stderr, "config %s:%d: eviction_policy invalida\n", path, line_no);
        return -1;
    }
    if (strcmp(key, "snapshot_path") == 0) {
        size_t len = strlen(value);
        if (len == 0 || len >= MR_CONFIG_PATH_MAX) {
            fprintf(stderr, "config %s:%d: snapshot_path invalido\n", path, line_no);
            return -1;
        }
        memcpy(cfg->snapshot_path, value, len + 1);
        cfg->has_snapshot_path = 1;
        return 0;
    }
    if (strcmp(key, "load_snapshot_on_start") == 0) {
        if (strcmp(value, "true") == 0) {
            cfg->load_snapshot = 1;
            return 0;
        }
        if (strcmp(value, "false") == 0) {
            cfg->load_snapshot = 0;
            return 0;
        }
        fprintf(stderr, "config %s:%d: load_snapshot_on_start invalido\n", path, line_no);
        return -1;
    }
    fprintf(stderr, "config %s:%d: opcao desconhecida '%s'\n", path, line_no, key);
    return -1;
}

mr_status mr_config_load(mr_file_config *cfg, const char *path)
{
    FILE *file;
    mr_file_config next;
    char line[MR_CONFIG_LINE_MAX];
    int line_no = 0;

    if (cfg == NULL || path == NULL || path[0] == '\0') {
        return MR_ERR_INVALID;
    }
    file = fopen(path, "r");
    if (file == NULL) {
        if (errno == ENOENT) {
            fprintf(stderr, "config %s: arquivo nao encontrado\n", path);
            return MR_ERR_NOT_FOUND;
        }
        fprintf(stderr, "config %s: nao foi possivel abrir\n", path);
        return MR_ERR_IO;
    }
    next = *cfg;
    while (fgets(line, (int)sizeof line, file) != NULL) {
        char *text;
        char *eq;
        size_t len;

        line_no++;
        len = strlen(line);
        if (len == sizeof line - 1 && line[len - 1] != '\n') {
            fprintf(stderr, "config %s:%d: linha longa demais\n", path, line_no);
            fclose(file);
            return MR_ERR_INVALID;
        }
        text = trim(line);
        if (text[0] == '\0' || text[0] == '#') {
            continue;
        }
        eq = strchr(text, '=');
        if (eq == NULL || eq == text) {
            fprintf(stderr, "config %s:%d: esperado chave=valor\n", path, line_no);
            fclose(file);
            return MR_ERR_INVALID;
        }
        *eq = '\0';
        text = trim(text);
        eq = trim(eq + 1);
        if (text[0] == '\0' || apply_pair(&next, text, eq, line_no, path) != 0) {
            fclose(file);
            return MR_ERR_INVALID;
        }
    }
    if (ferror(file)) {
        fprintf(stderr, "config %s: falha de leitura\n", path);
        fclose(file);
        return MR_ERR_IO;
    }
    fclose(file);
    if (next.load_snapshot && !next.has_snapshot_path) {
        fprintf(stderr, "config %s: load_snapshot_on_start sem snapshot_path\n", path);
        return MR_ERR_INVALID;
    }
    *cfg = next;
    return MR_OK;
}

mr_status mr_config_ensure_snapshot_dir(const char *path)
{
    char dir[MR_CONFIG_PATH_MAX];
    char *slash;
    size_t len;

    if (path == NULL || path[0] == '\0') {
        return MR_OK;
    }
    len = strlen(path);
    if (len >= sizeof dir) {
        return MR_ERR_LIMIT;
    }
    memcpy(dir, path, len + 1);
    slash = strrchr(dir, '/');
    if (slash == NULL || slash == dir) {
        return MR_OK;
    }
    *slash = '\0';
    if (mkdir(dir, (mode_t)0755) != 0 && errno != EEXIST) {
        fprintf(stderr, "snapshot: nao criou o diretorio %s\n", dir);
        return MR_ERR_IO;
    }
    return MR_OK;
}
