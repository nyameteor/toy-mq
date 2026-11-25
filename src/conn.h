/* Connection layer: per-connection buffers, command execution, and the
 * connection state machine. No syscalls: the server layer moves bytes between
 * sockets and these buffers. See docs/spec.md for rules C, W, B, M, E and S.
 *
 * Closing is deferred. conn_fail() marks a connection closed and takes it off
 * every list the broker uses, but the memory and the fd stay valid until the
 * server reaps it at the end of the loop iteration. This keeps a handler from
 * freeing a connection that another event in the same batch still points to. */
#ifndef MQ_CONN_H
#define MQ_CONN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "broker.h"
#include "buf.h"
#include "list.h"
#include "parser.h"

/* CONN_CLOSED is the terminal state: a close from any other state. */
typedef enum { CONN_OPEN, CONN_WAITING, CONN_CLOSING, CONN_CLOSED } conn_state_t;

/* Bytes read into `in` while a connection waits in BPOP, before reading pauses (B8). */
#define CONN_WAIT_INPUT_LIMIT (64 * 1024)

typedef struct conn conn_t;

/* State shared by all connections. */
typedef struct {
    broker_t  *broker;
    inflight_t inflight;
    size_t     max_message_size;
    size_t     out_limit;
    size_t     nconns;
    dlist_t    all;       /* every connection that is not yet reaped */
    dlist_t    pending;   /* connections to service after the current event (B6) */
    dlist_t    closed;    /* closed connections waiting to be reaped */
} app_t;

struct conn {
    int          tag;      /* owned by the server layer */
    int          fd;       /* owned by the server layer, -1 in tests */
    uint32_t     events;   /* epoll interest currently registered, server layer */
    conn_state_t state;
    bool         eof_seen;
    app_t       *app;
    buf_t        in, out;
    parser_t     parser;
    waiter_t     waiter;
    dlist_t      all_node, pending_node, closed_node;
};

void app_init(app_t *a, broker_t *b, size_t max_message_size,
              size_t max_inflight_bytes, size_t out_limit);

/* Returns NULL if memory ran out. The server owns fd until it reaps the connection. */
conn_t *conn_new(app_t *a, int fd);

/* Appends bytes read from the socket to the input buffer. Returns 0, or -1 if
 * memory ran out, in which case the connection has been failed. */
int  conn_input(conn_t *c, const void *data, size_t n);

/* Parses and executes the complete commands in the input buffer (C5, C6). */
void conn_run(conn_t *c);

/* The peer's sending side ended (C7, C8). */
void conn_eof(conn_t *c);

/* Closes the connection now: cancels its wait, frees any partial message, and
 * queues it for reaping. Idempotent. */
void conn_fail(conn_t *c);

/* Shutdown (S3, S4): answers a waiting BPOP with an error, drops unexecuted
 * input, and moves the connection to CLOSING. */
void conn_begin_shutdown(conn_t *c);

/* True once the connection is CLOSING and everything has been written. */
bool conn_done_closing(const conn_t *c);

/* Frees a closed connection. The server closes the fd first. */
void conn_destroy(conn_t *c);

/* Moves the connections that are pending right now into `batch`. */
void    app_take_pending(app_t *a, dlist_t *batch);
conn_t *conn_pop_pending(dlist_t *batch);

/* Returns the next closed connection to reap, or NULL. */
conn_t *app_pop_closed(app_t *a);

/* Asserts the invariants that span layers (I1-I7). Does nothing under NDEBUG. */
void app_check_invariants(const app_t *a);

#endif
