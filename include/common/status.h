#ifndef MR_STATUS_H
#define MR_STATUS_H

/*
 * Código de retorno usado por todos os módulos.
 * MR_OK é zero para permitir checagens diretas (if (status != MR_OK)).
 * Os demais valores não são códigos de errno: cada módulo traduz a falha
 * para um destes status e deixa o detalhe no log, quando houver.
 */
typedef enum mr_status {
    MR_OK = 0,
    MR_ERR_NOMEM,     /* malloc/calloc/realloc falhou */
    MR_ERR_NOT_FOUND, /* chave ausente */
    MR_ERR_TYPE,      /* comando incompatível com o tipo do valor */
    MR_ERR_INVALID,   /* argumento nulo, tamanho inválido ou estado ilegal */
    MR_ERR_LIMIT,     /* limite de memória, tamanho ou inteiro estourado */
    MR_ERR_IO,        /* leitura ou escrita falhou */
    MR_ERR_CORRUPT    /* dado persistido inválido */
} mr_status;

/* Texto curto e estável para logs e testes. Nunca retorna NULL. */
const char *mr_status_string(mr_status status);

#endif
