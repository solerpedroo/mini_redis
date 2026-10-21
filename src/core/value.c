#include "core/value.h"

#include "common/alloc.h"

#include <string.h>

typedef struct mr_list_node {
    unsigned char *data;
    size_t length;
    struct mr_list_node *prev;
    struct mr_list_node *next;
} mr_list_node;

struct mr_list {
    mr_list_node *head;
    mr_list_node *tail;
    size_t count;
    size_t bytes;
};

static void list_free(mr_list *list)
{
    mr_list_node *cur;

    if (list == NULL) {
        return;
    }
    cur = list->head;
    while (cur != NULL) {
        mr_list_node *next = cur->next;
        mr_free(cur->data);
        mr_free(cur);
        cur = next;
    }
    mr_free(list);
}

static mr_list_node *node_create(const void *data, size_t len)
{
    mr_bytes copy = {0};
    mr_list_node *node;
    mr_status status;

    status = mr_bytes_copy(&copy, data, len);
    if (status != MR_OK) {
        return NULL;
    }
    node = mr_calloc(1, sizeof(*node));
    if (node == NULL) {
        mr_bytes_free(&copy);
        return NULL;
    }
    node->data = copy.data;
    node->length = copy.length;
    return node;
}

static void node_link_left(mr_list *list, mr_list_node *node)
{
    node->next = list->head;
    node->prev = NULL;
    if (list->head != NULL) {
        list->head->prev = node;
    } else {
        list->tail = node;
    }
    list->head = node;
}

static void node_link_right(mr_list *list, mr_list_node *node)
{
    node->prev = list->tail;
    node->next = NULL;
    if (list->tail != NULL) {
        list->tail->next = node;
    } else {
        list->head = node;
    }
    list->tail = node;
}

static mr_list_node *node_unlink_left(mr_list *list)
{
    mr_list_node *node = list->head;

    if (node == NULL) {
        return NULL;
    }
    list->head = node->next;
    if (list->head != NULL) {
        list->head->prev = NULL;
    } else {
        list->tail = NULL;
    }
    node->prev = NULL;
    node->next = NULL;
    return node;
}

static mr_list_node *node_unlink_right(mr_list *list)
{
    mr_list_node *node = list->tail;

    if (node == NULL) {
        return NULL;
    }
    list->tail = node->prev;
    if (list->tail != NULL) {
        list->tail->next = NULL;
    } else {
        list->head = NULL;
    }
    node->prev = NULL;
    node->next = NULL;
    return node;
}

mr_status mr_value_init_string(mr_value *out, const void *data, size_t len)
{
    mr_bytes copy;
    mr_status status;

    if (out == NULL || out->type != MR_VALUE_NONE) {
        return MR_ERR_INVALID;
    }

    status = mr_bytes_copy(&copy, data, len);
    if (status != MR_OK) {
        return status;
    }

    out->type = MR_VALUE_STRING;
    out->as.string = copy;
    return MR_OK;
}

mr_status mr_value_init_integer(mr_value *out, int64_t number)
{
    if (out == NULL || out->type != MR_VALUE_NONE) {
        return MR_ERR_INVALID;
    }
    out->type = MR_VALUE_INTEGER;
    out->as.integer = number;
    return MR_OK;
}

mr_status mr_value_init_list(mr_value *out)
{
    mr_list *list;

    if (out == NULL || out->type != MR_VALUE_NONE) {
        return MR_ERR_INVALID;
    }
    list = mr_calloc(1, sizeof(*list));
    if (list == NULL) {
        return MR_ERR_NOMEM;
    }
    out->type = MR_VALUE_LIST;
    out->as.list = list;
    return MR_OK;
}

void mr_value_destroy(mr_value *value)
{
    if (value == NULL) {
        return;
    }
    if (value->type == MR_VALUE_STRING) {
        mr_bytes_free(&value->as.string);
    } else if (value->type == MR_VALUE_LIST) {
        list_free(value->as.list);
        value->as.list = NULL;
    }
    memset(value, 0, sizeof(*value));
}

mr_status mr_value_clone(mr_value *out, const mr_value *source)
{
    mr_list_node *cur;
    mr_status status;

    if (out == NULL || source == NULL || out->type != MR_VALUE_NONE) {
        return MR_ERR_INVALID;
    }

    switch (source->type) {
    case MR_VALUE_NONE:
        return MR_OK;
    case MR_VALUE_STRING:
        return mr_value_init_string(out, source->as.string.data, source->as.string.length);
    case MR_VALUE_INTEGER:
        return mr_value_init_integer(out, source->as.integer);
    case MR_VALUE_LIST:
        status = mr_value_init_list(out);
        if (status != MR_OK) {
            return status;
        }
        for (cur = source->as.list->head; cur != NULL; cur = cur->next) {
            status = mr_value_list_push(out, false, cur->data, cur->length);
            if (status != MR_OK) {
                mr_value_destroy(out);
                return status;
            }
        }
        return MR_OK;
    }
    return MR_ERR_TYPE;
}

size_t mr_value_payload(const mr_value *value)
{
    if (value == NULL) {
        return 0;
    }
    if (value->type == MR_VALUE_STRING) {
        return value->as.string.length;
    }
    if (value->type == MR_VALUE_LIST && value->as.list != NULL) {
        return value->as.list->bytes;
    }
    return 0;
}

size_t mr_value_overhead(const mr_value *value)
{
    size_t nodes;

    if (value == NULL || value->type != MR_VALUE_LIST || value->as.list == NULL) {
        return 0;
    }
    if (value->as.list->count > (SIZE_MAX - sizeof(mr_list)) / sizeof(mr_list_node)) {
        return SIZE_MAX;
    }
    nodes = value->as.list->count * sizeof(mr_list_node);
    return sizeof(mr_list) + nodes;
}

size_t mr_value_list_count(const mr_value *value)
{
    if (value == NULL || value->type != MR_VALUE_LIST || value->as.list == NULL) {
        return 0;
    }
    return value->as.list->count;
}

mr_status mr_value_list_push(mr_value *value, bool to_left, const void *data, size_t len)
{
    mr_list *list;
    mr_list_node *node;

    if (value == NULL || value->type != MR_VALUE_LIST || value->as.list == NULL) {
        return MR_ERR_TYPE;
    }
    if (data == NULL && len > 0) {
        return MR_ERR_INVALID;
    }
    list = value->as.list;
    if (list->count >= MR_LIST_MAX_COUNT) {
        return MR_ERR_LIMIT;
    }
    if (len > SIZE_MAX - list->bytes) {
        return MR_ERR_LIMIT;
    }

    node = node_create(data, len);
    if (node == NULL) {
        return MR_ERR_NOMEM;
    }
    if (to_left) {
        node_link_left(list, node);
    } else {
        node_link_right(list, node);
    }
    list->count++;
    list->bytes += len;
    return MR_OK;
}

mr_status mr_value_list_pop(mr_value *value, bool from_left, mr_bytes *out)
{
    mr_list *list;
    mr_list_node *node;
    mr_status status;

    if (out == NULL) {
        return MR_ERR_INVALID;
    }
    out->data = NULL;
    out->length = 0;
    if (value == NULL || value->type != MR_VALUE_LIST || value->as.list == NULL) {
        return MR_ERR_TYPE;
    }
    list = value->as.list;
    node = from_left ? list->head : list->tail;
    if (node == NULL) {
        return MR_ERR_NOT_FOUND;
    }
    /* Copia antes de soltar o nó: falha de memória não esvazia a lista. */
    status = mr_bytes_copy(out, node->data, node->length);
    if (status != MR_OK) {
        return status;
    }
    if (from_left) {
        node_unlink_left(list);
    } else {
        node_unlink_right(list);
    }
    if (list->bytes >= node->length) {
        list->bytes -= node->length;
    } else {
        list->bytes = 0;
    }
    if (list->count > 0) {
        list->count--;
    }
    mr_free(node->data);
    mr_free(node);
    return MR_OK;
}

static int range_bounds(size_t len, int64_t start, int64_t stop, size_t *from, size_t *to)
{
    int64_t a = start;
    int64_t b = stop;

    if (len == 0) {
        return 0;
    }
    if (a < 0) {
        if (a < -(int64_t)len) {
            a = 0;
        } else {
            a += (int64_t)len;
        }
    }
    if (b < 0) {
        if (b < -(int64_t)len) {
            return 0;
        }
        b += (int64_t)len;
    }
    if (a > b || a >= (int64_t)len) {
        return 0;
    }
    if (b >= (int64_t)len) {
        b = (int64_t)len - 1;
    }
    *from = (size_t)a;
    *to = (size_t)b;
    return 1;
}

mr_status mr_value_list_range(const mr_value *value, int64_t start, int64_t stop,
                              mr_bytes **items, size_t *count)
{
    const mr_list *list;
    mr_list_node *cur;
    mr_bytes *copied;
    size_t from = 0;
    size_t to = 0;
    size_t span;
    size_t index;
    size_t n;

    if (items == NULL || count == NULL) {
        return MR_ERR_INVALID;
    }
    *items = NULL;
    *count = 0;
    if (value == NULL || value->type != MR_VALUE_LIST || value->as.list == NULL) {
        return MR_ERR_TYPE;
    }
    list = value->as.list;
    if (!range_bounds(list->count, start, stop, &from, &to)) {
        return MR_OK;
    }
    span = to - from + 1;
    if (span > MR_LIST_RANGE_MAX) {
        return MR_ERR_LIMIT;
    }

    copied = mr_calloc(span, sizeof(*copied));
    if (copied == NULL) {
        return MR_ERR_NOMEM;
    }
    cur = list->head;
    index = 0;
    n = 0;
    while (cur != NULL && index <= to) {
        if (index >= from) {
            mr_status status = mr_bytes_copy(&copied[n], cur->data, cur->length);
            if (status != MR_OK) {
                while (n > 0) {
                    n--;
                    mr_bytes_free(&copied[n]);
                }
                mr_free(copied);
                return status;
            }
            n++;
        }
        cur = cur->next;
        index++;
    }

    *items = copied;
    *count = n;
    return MR_OK;
}

mr_status mr_value_list_foreach(const mr_value *value,
                                mr_status (*visit)(const void *data, size_t len, void *ctx),
                                void *ctx)
{
    const mr_list_node *cur;

    if (visit == NULL) {
        return MR_ERR_INVALID;
    }
    if (value == NULL || value->type != MR_VALUE_LIST || value->as.list == NULL) {
        return MR_ERR_TYPE;
    }
    for (cur = value->as.list->head; cur != NULL; cur = cur->next) {
        mr_status status = visit(cur->data, cur->length, ctx);
        if (status != MR_OK) {
            return status;
        }
    }
    return MR_OK;
}
