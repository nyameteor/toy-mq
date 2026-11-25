#include "buf.h"

#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "mem.h"

#define BUF_MIN_CAP   256
#define BUF_SHRINK_AT (64 * 1024)   /* release memory of an emptied buffer above this */

void buf_init(buf_t *b)
{
    b->data = NULL;
    b->off = b->len = b->cap = 0;
}

void buf_free(buf_t *b)
{
    mq_free(b->data);
    buf_init(b);
}

int buf_append(buf_t *b, const void *p, size_t n)
{
    if (n == 0)
        return 0;
    if (n > SIZE_MAX - b->len)
        return -1;

    size_t need = b->len + n;
    if (b->off + need > b->cap) {
        if (need <= b->cap) {
            /* Enough room if the unread bytes move to the front. */
            memmove(b->data, b->data + b->off, b->len);
            b->off = 0;
        } else {
            size_t cap = b->cap ? b->cap : BUF_MIN_CAP;
            while (cap < need) {
                if (cap > SIZE_MAX / 2) {
                    cap = need;
                    break;
                }
                cap *= 2;
            }
            unsigned char *d = mq_malloc(cap);
            if (!d)
                return -1;
            if (b->len)
                memcpy(d, b->data + b->off, b->len);
            mq_free(b->data);
            b->data = d;
            b->cap = cap;
            b->off = 0;
        }
    }
    memcpy(b->data + b->off + b->len, p, n);
    b->len += n;
    return 0;
}

void buf_consume(buf_t *b, size_t n)
{
    assert(n <= b->len);
    b->off += n;
    b->len -= n;
    if (b->len == 0) {
        b->off = 0;
        if (b->cap > BUF_SHRINK_AT)
            buf_free(b);
    }
}

void buf_clear(buf_t *b)
{
    buf_consume(b, b->len);
}
