#include <stdio.h>
#include <string.h>

int test_foundation(void);
int test_hashtable(void);

int main(int argc, char **argv)
{
    int failed = 0;

    if (argc > 1 && strcmp(argv[1], "foundation") == 0) {
        return test_foundation() == 0 ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "hashtable") == 0) {
        return test_hashtable() == 0 ? 0 : 1;
    }

    failed += test_foundation();
    failed += test_hashtable();
    if (failed != 0) {
        fprintf(stderr, "%d asserção(ões) falharam no total\n", failed);
        return 1;
    }
    return 0;
}
