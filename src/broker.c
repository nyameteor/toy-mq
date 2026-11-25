#include "broker.h"

#include <assert.h>

#include "mem.h"

struct broker {
    msg_t  *head, *tail;
    size_t  len, bytes;
    size_t  max_messages, max_bytes;
    dlist_t waiters;
    size_t  nwaiters;
};

msg_t *msg_new(size_t len)
{
    msg_t *m = mq_malloc(sizeof *m + len);
    if (!m)
        return NULL;
    m->next = NULL;
    m->len = len;
    return m;
}

void msg_free(msg_t *m)
{
    mq_free(m);
}

void waiter_init(waiter_t *w, void *owner)
{
    dlist_init(&w->node);
    w->owner = owner;
}

broker_t *broker_new(size_t max_messages, size_t max_bytes)
{
    if (max_messages == 0 || max_bytes == 0)
        return NULL;
    broker_t *b = mq_malloc(sizeof *b);
    if (!b)
        return NULL;
    b->head = b->tail = NULL;
    b->len = b->bytes = 0;
    b->max_messages = max_messages;
    b->max_bytes = max_bytes;
    dlist_init(&b->waiters);
    b->nwaiters = 0;
    return b;
}

void broker_free(broker_t *b)
{
    if (!b)
        return;
    assert(b->nwaiters == 0);
    msg_t *m = b->head;
    while (m) {
        msg_t *next = m->next;
        msg_free(m);
        m = next;
    }
    mq_free(b);
}

push_result_t broker_push(broker_t *b, msg_t *m, waiter_t **waiter)
{
    if (!dlist_empty(&b->waiters)) {
        /* Invariant I4: waiters exist only while the queue is empty. */
        waiter_t *w = container_of(b->waiters.next, waiter_t, node);
        dlist_remove(&w->node);
        b->nwaiters--;
        *waiter = w;
        return BROKER_HANDOFF;
    }

    /* Written so that it cannot overflow. */
    if (b->len >= b->max_messages || m->len > b->max_bytes - b->bytes)
        return BROKER_FULL;

    m->next = NULL;
    if (b->tail)
        b->tail->next = m;
    else
        b->head = m;
    b->tail = m;
    b->len++;
    b->bytes += m->len;
    return BROKER_QUEUED;
}

msg_t *broker_pop(broker_t *b)
{
    msg_t *m = b->head;
    if (!m)
        return NULL;
    b->head = m->next;
    if (!b->head)
        b->tail = NULL;
    m->next = NULL;
    b->len--;
    b->bytes -= m->len;
    return m;
}

msg_t *broker_pop_or_wait(broker_t *b, waiter_t *w)
{
    assert(!dlist_linked(&w->node));
    msg_t *m = broker_pop(b);
    if (m)
        return m;
    dlist_push_back(&b->waiters, &w->node);
    b->nwaiters++;
    return NULL;
}

void broker_cancel_wait(broker_t *b, waiter_t *w)
{
    if (!dlist_linked(&w->node))
        return;
    dlist_remove(&w->node);
    b->nwaiters--;
}

size_t broker_len(const broker_t *b)
{
    return b->len;
}

size_t broker_bytes(const broker_t *b)
{
    return b->bytes;
}

size_t broker_waiting(const broker_t *b)
{
    return b->nwaiters;
}

void broker_check_invariants(const broker_t *b)
{
#ifndef NDEBUG
    size_t count = 0, bytes = 0;
    for (const msg_t *m = b->head; m; m = m->next) {
        count++;
        bytes += m->len;
    }
    assert(count == b->len);
    assert(b->len <= b->max_messages);                  /* I1 */
    assert(b->bytes <= b->max_bytes);                   /* I2 */
    assert(b->bytes == bytes);                          /* I3 */
    assert(b->nwaiters == 0 || b->len == 0);            /* I4 */
    assert((b->head == NULL) == (b->tail == NULL));

    size_t waiters = 0;                                 /* I5: no duplicates */
    for (const dlist_t *n = b->waiters.next; n != &b->waiters; n = n->next) {
        waiters++;
        assert(waiters <= b->nwaiters);
    }
    assert(waiters == b->nwaiters);
#else
    (void)b;
#endif
}
