/* Intrusive circular doubly linked list.
 *
 * A node embedded in a struct is "linked" when it is part of a list, and
 * "self-linked" (prev == next == itself) when it is not. Removing a node works
 * without knowing which list it is on, which keeps cleanup paths simple. */
#ifndef MQ_LIST_H
#define MQ_LIST_H

#include <stdbool.h>
#include <stddef.h>

typedef struct dlist {
    struct dlist *prev, *next;
} dlist_t;

#define container_of(ptr, type, member) \
    ((type *)((char *)(ptr) - offsetof(type, member)))

static inline void dlist_init(dlist_t *n)
{
    n->prev = n->next = n;
}

static inline bool dlist_empty(const dlist_t *head)
{
    return head->next == head;
}

/* True if n is on some list. Not meaningful for a list head. */
static inline bool dlist_linked(const dlist_t *n)
{
    return n->next != n;
}

static inline void dlist_push_back(dlist_t *head, dlist_t *n)
{
    n->prev = head->prev;
    n->next = head;
    head->prev->next = n;
    head->prev = n;
}

static inline void dlist_remove(dlist_t *n)
{
    n->prev->next = n->next;
    n->next->prev = n->prev;
    dlist_init(n);
}

/* Moves every node of src to the end of dst. src becomes empty. */
static inline void dlist_move_all(dlist_t *dst, dlist_t *src)
{
    if (dlist_empty(src))
        return;
    src->next->prev = dst->prev;
    dst->prev->next = src->next;
    src->prev->next = dst;
    dst->prev = src->prev;
    dlist_init(src);
}

#endif
