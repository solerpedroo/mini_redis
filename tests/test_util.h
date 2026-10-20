#ifndef MR_TEST_UTIL_H
#define MR_TEST_UTIL_H

#include <stdio.h>

/*
 * Contador local a cada arquivo de teste (static neste header).
 * EXPECT registra a falha e segue, para um teste mostrar mais de um erro.
 */
static int mr_test_failures = 0;

#define EXPECT(cond)                                                         \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            mr_test_failures++;                                              \
        }                                                                    \
    } while (0)

static int mr_test_report(const char *name)
{
    if (mr_test_failures == 0) {
        printf("ok %s\n", name);
        return 0;
    }
    fprintf(stderr, "%s: %d asserção(ões) falharam\n", name, mr_test_failures);
    return mr_test_failures;
}

#endif
