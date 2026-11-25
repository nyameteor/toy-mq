#include "conn.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "mem.h"

void app_init(app_t *a, broker_t *b, size_t max_message_size,
              size_t max_inflight_bytes, size_t out_limit)
{
    a->broker = b;
    a->inflight.used = 0;
    a->inflight.max = max_inflight_bytes;
    a->max_message_size = max_message_size;
    a->out_limit = out_limit;
    a->nconns = 0;
    dlist_init(&a->all);
    dlist_init(&a->pending);
    dlist_init(&a->closed);
}

/* All state changes go through here. In debug builds it asserts that the change
 * is one the spec allows (see "Legal transitions"). */
static void set_state(conn_t *c, conn_state_t to)
{
#ifndef NDEBUG
    conn_state_t from = c->state;
    bool ok = (from == CONN_OPEN && (to == CONN_WAITING || to == CONN_CLOSING)) ||
              (from == CONN_WAITING && (to == CONN_OPEN || to == CONN_CLOSING)) ||
              (to == CONN_CLOSED && from != CONN_CLOSED);
    assert(ok);
#endif
    c->state = to;
}

conn_t *conn_new(app_t *a, int fd)
{
    conn_t *c = mq_malloc(sizeof *c);
    if (!c)
        return NULL;
    memset(c, 0, sizeof *c);
    c->fd = fd;
    c->state = CONN_OPEN;
    c->app = a;
    buf_init(&c->in);
    buf_init(&c->out);
    parser_init(&c->parser, &a->inflight, a->max_message_size);
    waiter_init(&c->waiter, c);
    dlist_init(&c->all_node);
    dlist_init(&c->pending_node);
    dlist_init(&c->closed_node);
    dlist_push_back(&a->all, &c->all_node);
    a->nconns++;
    return c;
}

void conn_fail(conn_t *c)
{
    if (c->state == CONN_CLOSED)
        return;
    /* Leave the waiter list first, so no later PUSH can pick this connection (B7). */
    broker_cancel_wait(c->app->broker, &c->waiter);
    parser_abort(&c->parser);   /* frees a partial message, releases its reservation */
    set_state(c, CONN_CLOSED);
    dlist_remove(&c->pending_node);
    dlist_push_back(&c->app->closed, &c->closed_node);
}

void conn_destroy(conn_t *c)
{
    assert(c->state == CONN_CLOSED);
    dlist_remove(&c->all_node);
    dlist_remove(&c->pending_node);
    dlist_remove(&c->closed_node);
    c->app->nconns--;
    parser_abort(&c->parser);
    buf_free(&c->in);
    buf_free(&c->out);
    mq_free(c);
}

/* Output helpers. A connection whose output cannot grow is closed (W2, E4). */

static bool out_append(conn_t *c, const void *p, size_t n)
{
    if (c->state == CONN_CLOSED)
        return false;
    if (buf_append(&c->out, p, n) < 0) {
        conn_fail(c);
        return false;
    }
    if (buf_len(&c->out) > c->app->out_limit) {
        conn_fail(c);
        return false;
    }
    return true;
}

static void reply_str(conn_t *c, const char *s)
{
    out_append(c, s, strlen(s));
}

static void reply_err(conn_t *c, const char *text)
{
    char line[96];
    int n = snprintf(line, sizeof line, "ERR %s\r\n", text);
    if (n > 0 && (size_t)n < sizeof line)
        out_append(c, line, (size_t)n);
}

/* Appends "MSG <n>\r\n<bytes>\r\n" and frees m: the payload now lives in `out`. */
static void reply_msg(conn_t *c, msg_t *m)
{
    char hdr[40];
    int n = snprintf(hdr, sizeof hdr, "MSG %zu\r\n", m->len);
    if (n > 0 && out_append(c, hdr, (size_t)n) &&
        out_append(c, m->data, m->len))
        out_append(c, "\r\n", 2);
    msg_free(m);
}

static void drop_input(conn_t *c)
{
    buf_clear(&c->in);
    parser_abort(&c->parser);
}

/* OPEN or WAITING -> CLOSING: flush what is in `out`, read nothing more. */
static void begin_closing(conn_t *c)
{
    if (c->state != CONN_OPEN && c->state != CONN_WAITING)
        return;
    broker_cancel_wait(c->app->broker, &c->waiter);
    drop_input(c);
    set_state(c, CONN_CLOSING);
}

/* Hands m to a connection that was waiting in BPOP (B4).
 *
 * The reply is now in the waiter's `out`, but this runs inside another
 * connection's handler, so the waiter is not written to here. It goes on the
 * pending list: after the current event the server runs any input it buffered
 * while waiting, writes its output, and refreshes its epoll interest (B6). */
static void deliver(conn_t *w, msg_t *m)
{
    assert(w->state == CONN_WAITING);
    set_state(w, CONN_OPEN);
    reply_msg(w, m);
    if (w->state == CONN_OPEN && !dlist_linked(&w->pending_node))
        dlist_push_back(&w->app->pending, &w->pending_node);
}

static void do_push(conn_t *c, msg_t *m)
{
    waiter_t *w = NULL;
    switch (broker_push(c->app->broker, m, &w)) {
    case BROKER_QUEUED:
        reply_str(c, "OK\r\n");
        break;
    case BROKER_HANDOFF:
        deliver(w->owner, m);
        reply_str(c, "OK\r\n");
        break;
    case BROKER_FULL:
        msg_free(m);
        reply_str(c, "FULL\r\n");
        break;
    }
}

static void do_pop(conn_t *c)
{
    msg_t *m = broker_pop(c->app->broker);
    if (m)
        reply_msg(c, m);
    else
        reply_str(c, "EMPTY\r\n");
}

static void do_bpop(conn_t *c)
{
    broker_t *b = c->app->broker;
    if (c->eof_seen) {
        /* The client will send nothing more, and EOF cannot be told apart from a
         * full close, so do not park (C7, C8). */
        msg_t *m = broker_pop(b);
        if (m)
            reply_msg(c, m);
        else
            begin_closing(c);
        return;
    }
    msg_t *m = broker_pop_or_wait(b, &c->waiter);
    if (m)
        reply_msg(c, m);
    else
        set_state(c, CONN_WAITING);
}

void conn_run(conn_t *c)
{
    while (c->state == CONN_OPEN) {
        command_t cmd;
        parse_status_t st = parser_next(&c->parser, &c->in, &cmd);

        if (st == PARSE_MORE)
            break;
        if (st == PARSE_FATAL) {
            reply_err(c, cmd.err);
            begin_closing(c);
            break;
        }

        switch (cmd.kind) {
        case CMD_PUSH:
            do_push(c, cmd.msg);
            break;
        case CMD_POP:
            do_pop(c);
            break;
        case CMD_BPOP:
            do_bpop(c);
            break;
        case CMD_QUIT:
            reply_str(c, "OK\r\n");
            begin_closing(c);
            break;
        case CMD_BAD:
            reply_err(c, cmd.err);
            break;
        }
    }

    /* Every complete command has been handled. Whatever is left is incomplete
     * and is never executed (C7, E3). */
    if (c->state == CONN_OPEN && c->eof_seen)
        begin_closing(c);
}

int conn_input(conn_t *c, const void *data, size_t n)
{
    if (c->state == CONN_CLOSED || c->state == CONN_CLOSING)
        return 0;
    if (buf_append(&c->in, data, n) < 0) {
        conn_fail(c);
        return -1;
    }
    return 0;
}

void conn_eof(conn_t *c)
{
    c->eof_seen = true;
    switch (c->state) {
    case CONN_OPEN:
        conn_run(c);   /* handles buffered commands, then moves to CLOSING (C7) */
        break;
    case CONN_WAITING:
        begin_closing(c);   /* cancels the wait (C8) */
        break;
    case CONN_CLOSING:
    case CONN_CLOSED:
        break;
    }
}

void conn_begin_shutdown(conn_t *c)
{
    switch (c->state) {
    case CONN_WAITING:
        begin_closing(c);
        reply_err(c, "shutting down");
        break;
    case CONN_OPEN:
        begin_closing(c);
        break;
    case CONN_CLOSING:
        drop_input(c);
        break;
    case CONN_CLOSED:
        break;
    }
}

bool conn_done_closing(const conn_t *c)
{
    return c->state == CONN_CLOSING && buf_len(&c->out) == 0;
}

void app_take_pending(app_t *a, dlist_t *batch)
{
    dlist_move_all(batch, &a->pending);
}

conn_t *conn_pop_pending(dlist_t *batch)
{
    if (dlist_empty(batch))
        return NULL;
    dlist_t *n = batch->next;
    dlist_remove(n);
    return container_of(n, conn_t, pending_node);
}

conn_t *app_pop_closed(app_t *a)
{
    if (dlist_empty(&a->closed))
        return NULL;
    dlist_t *n = a->closed.next;
    dlist_remove(n);
    return container_of(n, conn_t, closed_node);
}

void app_check_invariants(const app_t *a)
{
#ifndef NDEBUG
    broker_check_invariants(a->broker);

    size_t waiting = 0, reserved = 0, conns = 0;
    for (const dlist_t *n = a->all.next; n != &a->all; n = n->next) {
        const conn_t *c = container_of(n, conn_t, all_node);
        conns++;
        reserved += parser_reserved(&c->parser);
        if (c->state == CONN_WAITING)
            waiting++;
        /* A connection is on the waiter list exactly when it is WAITING. */
        assert((c->state == CONN_WAITING) == dlist_linked(&c->waiter.node));
    }
    assert(conns == a->nconns);
    assert(waiting == broker_waiting(a->broker));        /* I6 */
    assert(reserved == a->inflight.used);                /* I7 */
    assert(a->inflight.used <= a->inflight.max);
#else
    (void)a;
#endif
}
