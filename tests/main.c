#include <stdio.h>
#include <string.h>

int test_foundation(void);
int test_hashtable(void);
int test_datastore(void);
int test_parser(void);
int test_concurrency(void);
int test_cache(void);
int test_types(void);
int test_snapshot(void);
int test_stats(void);
int test_admin(void);
int test_config(void);

int main(int argc, char **argv)
{
    int failed = 0;

    if (argc > 1 && strcmp(argv[1], "foundation") == 0) {
        return test_foundation() == 0 ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "hashtable") == 0) {
        return test_hashtable() == 0 ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "datastore") == 0) {
        return test_datastore() == 0 ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "parser") == 0) {
        return test_parser() == 0 ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "concurrency") == 0) {
        return test_concurrency() == 0 ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "cache") == 0) {
        return test_cache() == 0 ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "types") == 0) {
        return test_types() == 0 ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "snapshot") == 0) {
        return test_snapshot() == 0 ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "stats") == 0) {
        return test_stats() == 0 ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "admin") == 0) {
        return test_admin() == 0 ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "config") == 0) {
        return test_config() == 0 ? 0 : 1;
    }

    failed += test_foundation();
    failed += test_hashtable();
    failed += test_datastore();
    failed += test_parser();
    failed += test_concurrency();
    failed += test_cache();
    failed += test_types();
    failed += test_snapshot();
    failed += test_stats();
    failed += test_admin();
    failed += test_config();
    if (failed != 0) {
        fprintf(stderr, "%d asserção(ões) falharam no total\n", failed);
        return 1;
    }
    return 0;
}
