#include "test_util.h"

#include "common/alloc.h"
#include "common/log.h"
#include "common/status.h"

#include <stdint.h>
#include <string.h>

int test_foundation(void)
{
    void *block;
    void *grown;

    EXPECT(strcmp(mr_status_string(MR_OK), "ok") == 0);
    EXPECT(strcmp(mr_status_string(MR_ERR_NOMEM), "out of memory") == 0);
    EXPECT(strcmp(mr_status_string(MR_ERR_NOT_FOUND), "not found") == 0);
    EXPECT(strcmp(mr_status_string(MR_ERR_TYPE), "wrong type") == 0);
    EXPECT(strcmp(mr_status_string(MR_ERR_INVALID), "invalid argument") == 0);
    EXPECT(strcmp(mr_status_string(MR_ERR_LIMIT), "limit exceeded") == 0);
    EXPECT(strcmp(mr_status_string(MR_ERR_IO), "io error") == 0);
    EXPECT(strcmp(mr_status_string(MR_ERR_CORRUPT), "corrupt data") == 0);
    EXPECT(strcmp(mr_status_string((mr_status)999), "unknown status") == 0);

    /* count * size não cabe em size_t: não pode alocar um bloco curto. */
    EXPECT(mr_calloc(SIZE_MAX, 2) == NULL);

    block = mr_malloc(16);
    EXPECT(block != NULL);
    grown = mr_realloc(block, 32);
    EXPECT(grown != NULL);
    if (grown != NULL) {
        mr_free(grown);
    } else {
        mr_free(block);
    }

    mr_alloc_fail_next();
    EXPECT(mr_malloc(8) == NULL);
    /* A falha é consumida uma vez; a próxima alocação volta ao normal. */
    block = mr_malloc(8);
    EXPECT(block != NULL);
    mr_free(block);

    mr_alloc_fail_next();
    mr_alloc_reset_fail();
    block = mr_calloc(4, sizeof(int));
    EXPECT(block != NULL);
    mr_free(block);

    mr_free(NULL);

    mr_log_set_level(MR_LOG_ERROR);
    EXPECT(mr_log_get_level() == MR_LOG_ERROR);
    /* Acima do nível atual: não escreve e não pode derrubar o processo. */
    mr_log(MR_LOG_DEBUG, "mensagem de debug %d", 1);
    mr_log(MR_LOG_INFO, "mensagem de info %s", "ocultada");
    mr_log(MR_LOG_ERROR, NULL);
    mr_log_set_level((mr_log_level)40);
    EXPECT(mr_log_get_level() == MR_LOG_ERROR);
    mr_log_set_level(MR_LOG_INFO);

    return mr_test_report("foundation");
}
