#include "config/config.h"
#include "test_util.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int write_file(const char *path, const char *text)
{
    FILE *file = fopen(path, "w");

    if (file == NULL) {
        return -1;
    }
    if (fputs(text, file) < 0) {
        fclose(file);
        return -1;
    }
    return fclose(file) == 0 ? 0 : -1;
}

int test_config(void)
{
    mr_file_config cfg;
    char path[64];
    char dir[80];
    struct stat st;

    snprintf(path, sizeof path, "/tmp/mr-conf-%d.conf", (int)getpid());
    snprintf(dir, sizeof dir, "/tmp/mr-data-%d", (int)getpid());
    unlink(path);
    rmdir(dir);

    mr_config_set_defaults(&cfg);
    EXPECT(cfg.port == 6379);
    EXPECT(cfg.worker_threads == 4);
    EXPECT(cfg.load_snapshot == 0);
    EXPECT(mr_config_load(&cfg, path) == MR_ERR_NOT_FOUND);
    EXPECT(cfg.port == 6379);

    EXPECT(write_file(path,
                      "# comentario\n"
                      "\n"
                      "port=1\n"
                      "port = 6400\n"
                      "worker_threads=2\n"
                      "eviction_policy=allkeys-lru\n"
                      "load_snapshot_on_start=false\n") == 0);
    EXPECT(mr_config_load(&cfg, path) == MR_OK);
    EXPECT(cfg.port == 6400);
    EXPECT(cfg.worker_threads == 2);
    EXPECT(cfg.eviction == MR_EVICT_ALLKEYS_LRU);
    EXPECT(cfg.max_clients == 128);

    EXPECT(write_file(path, "porta=1\n") == 0);
    EXPECT(mr_config_load(&cfg, path) == MR_ERR_INVALID);
    EXPECT(cfg.port == 6400);

    EXPECT(write_file(path, "load_snapshot_on_start=true\n") == 0);
    EXPECT(mr_config_load(&cfg, path) == MR_ERR_INVALID);
    EXPECT(cfg.load_snapshot == 0);

    EXPECT(write_file(path, "snapshot_path=./data/dump.mrdb\nload_snapshot_on_start=true\n") == 0);
    EXPECT(mr_config_load(&cfg, path) == MR_OK);
    EXPECT(cfg.has_snapshot_path == 1);
    EXPECT(cfg.load_snapshot == 1);
    EXPECT(strcmp(cfg.snapshot_path, "./data/dump.mrdb") == 0);

    {
        char nested[96];
        snprintf(nested, sizeof nested, "%s/dump.mrdb", dir);
        EXPECT(mr_config_ensure_snapshot_dir(nested) == MR_OK);
        EXPECT(stat(dir, &st) == 0 && S_ISDIR(st.st_mode));
        EXPECT(mr_config_ensure_snapshot_dir("dump.mrdb") == MR_OK);
        rmdir(dir);
    }

    unlink(path);
    return mr_test_report("config");
}
