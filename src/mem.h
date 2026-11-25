/* Allocation wrapper.
 *
 * All broker memory goes through these functions so that tests can
 *  - make the Nth next allocation fail (mq_alloc_fail_in), and
 *  - check that every allocation was freed (mq_live_allocs). */
#ifndef MQ_MEM_H
#define MQ_MEM_H

#include <stddef.h>

void *mq_malloc(size_t n);
void *mq_realloc(void *p, size_t n);
void  mq_free(void *p);

/* Test hook. If >= 0, the allocation after that many successful ones fails
 * (0 = the very next one), then the hook disables itself (-1). */
extern long mq_alloc_fail_in;

/* Allocations made through this module and not yet freed. */
long mq_live_allocs(void);

#endif
