#include "mem.h"

#include <stdlib.h>

long mq_alloc_fail_in = -1;
static long live_allocs;

static int should_fail(void)
{
    if (mq_alloc_fail_in < 0)
        return 0;
    if (mq_alloc_fail_in == 0) {
        mq_alloc_fail_in = -1;
        return 1;
    }
    mq_alloc_fail_in--;
    return 0;
}

void *mq_malloc(size_t n)
{
    if (should_fail())
        return NULL;
    void *p = malloc(n ? n : 1);
    if (p)
        live_allocs++;
    return p;
}

void *mq_realloc(void *p, size_t n)
{
    if (should_fail())
        return NULL;
    void *q = realloc(p, n ? n : 1);
    if (q && !p)
        live_allocs++;
    return q;
}

void mq_free(void *p)
{
    if (!p)
        return;
    live_allocs--;
    free(p);
}

long mq_live_allocs(void)
{
    return live_allocs;
}
