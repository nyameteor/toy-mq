/* Growable byte buffer used for connection input and output.
 *
 * Bytes are appended at the end and consumed from the front. Memory is
 * returned to the allocator once an emptied buffer has grown large, so an idle
 * connection does not keep a big buffer around. */
#ifndef MQ_BUF_H
#define MQ_BUF_H

#include <stddef.h>

typedef struct {
    unsigned char *data;
    size_t off;   /* start of the unread bytes inside data */
    size_t len;   /* number of unread bytes */
    size_t cap;   /* size of data */
} buf_t;

void buf_init(buf_t *b);
void buf_free(buf_t *b);

static inline size_t buf_len(const buf_t *b)
{
    return b->len;
}

static inline unsigned char *buf_ptr(const buf_t *b)
{
    return b->data + b->off;
}

/* Returns 0 on success, -1 if memory ran out. The buffer is unchanged on failure. */
int  buf_append(buf_t *b, const void *p, size_t n);

/* Drops the first n bytes. n must not exceed buf_len(). */
void buf_consume(buf_t *b, size_t n);

/* Drops all bytes. */
void buf_clear(buf_t *b);

#endif
