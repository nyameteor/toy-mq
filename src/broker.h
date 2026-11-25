/* Broker core: a bounded FIFO queue and a FIFO list of waiting consumers.
 *
 * No I/O and no syscalls. The core never allocates after broker_new(): messages
 * and waiters carry their own list links, so push and pop cannot fail for lack
 * of memory. See docs/spec.md for the rules (Q1-Q5, B1-B5, B7) and invariants. */
#ifndef MQ_BROKER_H
#define MQ_BROKER_H

#include <stddef.h>

#include "list.h"

/* One malloc per message. `next` links the message into the queue. */
typedef struct msg {
    struct msg *next;
    size_t len;
    unsigned char data[];
} msg_t;

/* Returns NULL if memory ran out. */
msg_t *msg_new(size_t len);
void   msg_free(msg_t *m);

/* A consumer parked by BPOP. The caller embeds one in its connection and sets
 * `owner` to it. The broker links it into the waiter list while it waits. */
typedef struct waiter {
    dlist_t node;
    void   *owner;
} waiter_t;

void waiter_init(waiter_t *w, void *owner);

typedef struct broker broker_t;

typedef enum { BROKER_QUEUED, BROKER_HANDOFF, BROKER_FULL } push_result_t;

/* Both limits must be positive. Returns NULL on failure. */
broker_t *broker_new(size_t max_messages, size_t max_bytes);

/* Frees the queued messages. Waiters must have been cancelled first. */
void broker_free(broker_t *b);

/* BROKER_QUEUED:  the broker owns m.
 * BROKER_HANDOFF: *waiter is the longest-waiting consumer, already removed from
 *                 the waiter list. The caller passes m to it. m is not queued
 *                 and is not counted against the queue limits.
 * BROKER_FULL:    queueing m would exceed max_messages or max_bytes.
 *                 The caller keeps m. */
push_result_t broker_push(broker_t *b, msg_t *m, waiter_t **waiter);

/* POP: returns the oldest message (the caller owns it), or NULL if empty. */
msg_t *broker_pop(broker_t *b);

/* BPOP: returns the oldest message, or NULL after appending w to the waiter
 * list. w must not already be waiting. */
msg_t *broker_pop_or_wait(broker_t *b, waiter_t *w);

/* Removes w from the waiter list if it is there. */
void broker_cancel_wait(broker_t *b, waiter_t *w);

size_t broker_len(const broker_t *b);       /* queued messages */
size_t broker_bytes(const broker_t *b);     /* queued payload bytes */
size_t broker_waiting(const broker_t *b);   /* parked consumers */

/* Asserts invariants I1-I5 of the spec. Does nothing when NDEBUG is defined. */
void broker_check_invariants(const broker_t *b);

#endif
