/* Tests of the connection layer without sockets: bytes go in with conn_input(),
 * replies are read back from `out`. This is where the spec's connection,
 * BPOP, EOF, memory and shutdown rules are checked at unit level. */

#include "broker.h"
#include "conn.h"
#include "mqtest.h"

typedef struct {
    broker_t *broker;
    app_t     app;
} world_t;

static void world_init(world_t *w, size_t max_msgs, size_t max_bytes, size_t max_msg_size,
                       size_t max_inflight, size_t out_limit)
{
    w->broker = broker_new(max_msgs, max_bytes);
    ASSERT(w->broker != NULL);
    app_init(&w->app, w->broker, max_msg_size, max_inflight, out_limit);
}

static void world_default(world_t *w)
{
    world_init(w, 16, 1024, 256, 1024, 64 * 1024);
}

/* Reaps closed connections, then destroys the live ones. Checks the end state. */
static void world_done(world_t *w)
{
    conn_t *c;
    while ((c = app_pop_closed(&w->app)) != NULL)
        conn_destroy(c);
    /* Close what is still open, the way the server does at exit. */
    while (!dlist_empty(&w->app.all)) {
        c = container_of(w->app.all.next, conn_t, all_node);
        conn_fail(c);
        while ((c = app_pop_closed(&w->app)) != NULL)
            conn_destroy(c);
    }
    ASSERT_EQ(w->app.nconns, 0);
    ASSERT_EQ(w->app.inflight.used, 0);
    msg_t *m;
    while ((m = broker_pop(w->broker)) != NULL)
        msg_free(m);
    broker_free(w->broker);
}

static conn_t *new_conn(world_t *w)
{
    conn_t *c = conn_new(&w->app, -1);
    ASSERT(c != NULL);
    return c;
}

/* Runs pending connections, as the event loop does after each iteration (B6). */
static void run_pending(world_t *w)
{
    dlist_t batch;
    dlist_init(&batch);
    app_take_pending(&w->app, &batch);
    conn_t *c;
    while ((c = conn_pop_pending(&batch)) != NULL)
        conn_run(c);
}

static void send_bytes(conn_t *c, const void *data, size_t n)
{
    ASSERT_EQ(conn_input(c, data, n), 0);
    conn_run(c);
    app_check_invariants(c->app);
}

static void send_str(conn_t *c, const char *s)
{
    send_bytes(c, s, strlen(s));
}

/* Compares everything in `out` with the expected bytes, then drains it. */
static void expect_out_n(conn_t *c, const void *expect, size_t n)
{
    if (buf_len(&c->out) != n || (n > 0 && memcmp(buf_ptr(&c->out), expect, n) != 0)) {
        fprintf(stderr, "output mismatch: expected %zu bytes, got %zu: \"", n,
                buf_len(&c->out));
        fwrite(buf_ptr(&c->out), 1, buf_len(&c->out), stderr);
        fprintf(stderr, "\"\n");
        exit(1);
    }
    buf_clear(&c->out);
}

static void expect_out(conn_t *c, const char *s)
{
    expect_out_n(c, s, strlen(s));
}

static void test_push_pop(void)
{
    world_t w;
    world_default(&w);
    conn_t *c = new_conn(&w);

    send_str(c, "PUSH 5\r\nhello\r\n");
    expect_out(c, "OK\r\n");
    send_str(c, "POP\r\n");
    expect_out(c, "MSG 5\r\nhello\r\n");
    send_str(c, "POP\r\n");
    expect_out(c, "EMPTY\r\n");
    world_done(&w);
}

static void test_payload_with_crlf_and_nul_round_trips(void)
{
    world_t w;
    world_default(&w);
    conn_t *c = new_conn(&w);
    static const char body[] = "a\r\nb\0c";
    send_bytes(c, "PUSH 6\r\n", 8);
    send_bytes(c, body, 6);
    send_bytes(c, "\r\nPOP\r\n", 7);
    static const char expect[] = "OK\r\nMSG 6\r\na\r\nb\0c\r\n";
    expect_out_n(c, expect, sizeof expect - 1);
    world_done(&w);
}

static void test_queue_survives_connections(void)   /* Q2 */
{
    world_t w;
    world_default(&w);
    conn_t *a = new_conn(&w);
    send_str(a, "PUSH 1\r\nx\r\n");
    expect_out(a, "OK\r\n");
    conn_fail(a);
    conn_t *b = new_conn(&w);
    send_str(b, "POP\r\n");
    expect_out(b, "MSG 1\r\nx\r\n");
    world_done(&w);
}

static void test_pipelined_commands_reply_in_order(void)   /* C5, C6 */
{
    world_t w;
    world_default(&w);
    conn_t *c = new_conn(&w);
    char big[2000];
    size_t n = 0;
    for (int i = 0; i < 100; i++)
        n += (size_t)sprintf(big + n, "PUSH 1\r\n%c\r\n", 'a' + i % 10);
    /* 16 slots: the first 16 are queued, the rest are FULL. */
    send_bytes(c, big, n);
    char expect[2000];
    size_t e = 0;
    for (int i = 0; i < 100; i++)
        e += (size_t)sprintf(expect + e, "%s", i < 16 ? "OK\r\n" : "FULL\r\n");
    expect_out_n(c, expect, e);
    world_done(&w);
}

static void test_message_count_limit(void)   /* Q2, Q5 */
{
    world_t w;
    world_init(&w, 2, 1000, 100, 1000, 64 * 1024);
    conn_t *c = new_conn(&w);
    send_str(c, "PUSH 1\r\na\r\nPUSH 1\r\nb\r\nPUSH 1\r\nc\r\n");
    expect_out(c, "OK\r\nOK\r\nFULL\r\n");
    send_str(c, "POP\r\nPUSH 1\r\nc\r\n");
    expect_out(c, "MSG 1\r\na\r\nOK\r\n");
    world_done(&w);
}

static void test_byte_limit(void)   /* Q5 */
{
    world_t w;
    world_init(&w, 100, 10, 10, 100, 64 * 1024);
    conn_t *c = new_conn(&w);
    send_str(c, "PUSH 6\r\n123456\r\nPUSH 5\r\n12345\r\nPUSH 4\r\n1234\r\n");
    expect_out(c, "OK\r\nFULL\r\nOK\r\n");
    ASSERT_EQ(broker_bytes(w.broker), 10);
    send_str(c, "POP\r\n");
    expect_out(c, "MSG 6\r\n123456\r\n");
    ASSERT_EQ(broker_bytes(w.broker), 4);
    world_done(&w);
}

static void test_unknown_command_keeps_connection_open(void)   /* E2 */
{
    world_t w;
    world_default(&w);
    conn_t *c = new_conn(&w);
    send_str(c, "NOPE\r\nPOP\r\n");
    expect_out(c, "ERR unknown command\r\nEMPTY\r\n");
    ASSERT_EQ(c->state, CONN_OPEN);
    world_done(&w);
}

static void test_framing_error_closes_after_error_reply(void)   /* E1 */
{
    world_t w;
    world_default(&w);
    conn_t *c = new_conn(&w);
    send_str(c, "PUSH 999999\r\n");
    expect_out(c, "ERR message too large\r\n");
    ASSERT_EQ(c->state, CONN_CLOSING);
    ASSERT(conn_done_closing(c));   /* nothing left to flush */
    world_done(&w);
}

static void test_quit(void)
{
    world_t w;
    world_default(&w);
    conn_t *c = new_conn(&w);
    send_str(c, "QUIT\r\nPOP\r\n");   /* the POP after QUIT is never run */
    expect_out(c, "OK\r\n");
    ASSERT_EQ(c->state, CONN_CLOSING);
    world_done(&w);
}

/* ---- BPOP ---------------------------------------------------------------- */

static void test_bpop_takes_queued_message(void)   /* B1 */
{
    world_t w;
    world_default(&w);
    conn_t *c = new_conn(&w);
    send_str(c, "PUSH 1\r\nx\r\nBPOP\r\n");
    expect_out(c, "OK\r\nMSG 1\r\nx\r\n");
    ASSERT_EQ(c->state, CONN_OPEN);
    world_done(&w);
}

static void test_bpop_parks_and_push_hands_off(void)   /* B2, B4, B5 */
{
    world_t w;
    world_default(&w);
    conn_t *consumer = new_conn(&w);
    conn_t *producer = new_conn(&w);

    send_str(consumer, "BPOP\r\n");
    ASSERT_EQ(consumer->state, CONN_WAITING);
    ASSERT_EQ(broker_waiting(w.broker), 1);
    expect_out(consumer, "");

    send_str(producer, "PUSH 5\r\nhello\r\n");
    expect_out(producer, "OK\r\n");
    expect_out(consumer, "MSG 5\r\nhello\r\n");
    ASSERT_EQ(consumer->state, CONN_OPEN);
    ASSERT_EQ(broker_len(w.broker), 0);   /* never queued */
    /* The server only writes the waiter's reply if the waiter is serviced after
     * the event, so a handoff must always leave it on the pending list. */
    ASSERT(dlist_linked(&consumer->pending_node));
    world_done(&w);
}

static void test_waiters_served_in_fifo_order(void)   /* B3 */
{
    world_t w;
    world_default(&w);
    conn_t *a = new_conn(&w), *b = new_conn(&w), *c = new_conn(&w);
    conn_t *p = new_conn(&w);
    send_str(a, "BPOP\r\n");
    send_str(b, "BPOP\r\n");
    send_str(c, "BPOP\r\n");
    send_str(p, "PUSH 1\r\n1\r\nPUSH 1\r\n2\r\nPUSH 1\r\n3\r\n");
    expect_out(p, "OK\r\nOK\r\nOK\r\n");
    expect_out(a, "MSG 1\r\n1\r\n");
    expect_out(b, "MSG 1\r\n2\r\n");
    expect_out(c, "MSG 1\r\n3\r\n");
    world_done(&w);
}

static void test_pop_does_not_take_from_waiters(void)   /* B5 */
{
    world_t w;
    world_default(&w);
    conn_t *waiter = new_conn(&w), *other = new_conn(&w);
    send_str(waiter, "BPOP\r\n");
    send_str(other, "POP\r\n");
    expect_out(other, "EMPTY\r\n");
    ASSERT_EQ(waiter->state, CONN_WAITING);
    world_done(&w);
}

static void test_input_while_waiting_is_buffered_then_run(void)   /* C6, B6, B8 */
{
    world_t w;
    world_default(&w);
    conn_t *consumer = new_conn(&w), *producer = new_conn(&w);

    /* BPOP and a PUSH in the same write. The PUSH must wait. */
    send_str(consumer, "BPOP\r\nPUSH 1\r\nz\r\n");
    ASSERT_EQ(consumer->state, CONN_WAITING);
    ASSERT_EQ(broker_len(w.broker), 0);

    send_str(producer, "PUSH 1\r\nx\r\n");
    expect_out(producer, "OK\r\n");
    ASSERT_EQ(consumer->state, CONN_OPEN);
    /* The handoff answered the BPOP. The buffered PUSH has not run yet (B6). */
    expect_out(consumer, "MSG 1\r\nx\r\n");
    ASSERT_EQ(broker_len(w.broker), 0);
    ASSERT(dlist_linked(&consumer->pending_node));

    run_pending(&w);
    expect_out(consumer, "OK\r\n");
    ASSERT_EQ(broker_len(w.broker), 1);   /* now its own PUSH was queued */
    app_check_invariants(&w.app);
    world_done(&w);
}

static void test_waiting_connection_can_be_woken_into_another_bpop(void)
{
    world_t w;
    world_default(&w);
    conn_t *consumer = new_conn(&w), *producer = new_conn(&w);
    send_str(consumer, "BPOP\r\nBPOP\r\n");
    send_str(producer, "PUSH 1\r\na\r\n");
    run_pending(&w);   /* the second BPOP runs and parks again */
    ASSERT_EQ(consumer->state, CONN_WAITING);
    expect_out(consumer, "MSG 1\r\na\r\n");
    send_str(producer, "PUSH 1\r\nb\r\n");
    expect_out(consumer, "MSG 1\r\nb\r\n");
    world_done(&w);
}

/* ---- disconnects and EOF ------------------------------------------------ */

static void test_failed_waiter_is_removed_from_waiter_list(void)   /* B7, C9 */
{
    world_t w;
    world_default(&w);
    conn_t *dead = new_conn(&w), *alive = new_conn(&w), *p = new_conn(&w);
    send_str(dead, "BPOP\r\n");
    send_str(alive, "BPOP\r\n");
    conn_fail(dead);
    ASSERT_EQ(broker_waiting(w.broker), 1);
    app_check_invariants(&w.app);

    send_str(p, "PUSH 1\r\nx\r\n");
    expect_out(alive, "MSG 1\r\nx\r\n");   /* skipped the dead waiter */
    world_done(&w);
}

static void test_message_is_queued_when_only_waiter_failed(void)
{
    world_t w;
    world_default(&w);
    conn_t *dead = new_conn(&w), *p = new_conn(&w), *q = new_conn(&w);
    send_str(dead, "BPOP\r\n");
    conn_fail(dead);
    send_str(p, "PUSH 1\r\nx\r\n");
    expect_out(p, "OK\r\n");
    ASSERT_EQ(broker_len(w.broker), 1);
    send_str(q, "POP\r\n");
    expect_out(q, "MSG 1\r\nx\r\n");
    world_done(&w);
}

static void test_eof_answers_complete_commands_then_closes(void)   /* C7 */
{
    world_t w;
    world_default(&w);
    conn_t *c = new_conn(&w);
    ASSERT_EQ(conn_input(c, "PUSH 1\r\nx\r\nPOP\r\n", 16), 0);
    conn_eof(c);
    expect_out(c, "OK\r\nMSG 1\r\nx\r\n");
    ASSERT_EQ(c->state, CONN_CLOSING);
    ASSERT(conn_done_closing(c));
    world_done(&w);
}

static void test_eof_in_the_middle_of_a_command_executes_nothing(void)   /* C7, E3 */
{
    world_t w;
    world_default(&w);
    conn_t *c = new_conn(&w);
    send_str(c, "PUSH 10\r\nabc");
    ASSERT_EQ(w.app.inflight.used, 10);
    conn_eof(c);
    ASSERT_EQ(w.app.inflight.used, 0);   /* the partial message is gone */
    ASSERT_EQ(broker_len(w.broker), 0);  /* and never queued */
    expect_out(c, "");
    ASSERT_EQ(c->state, CONN_CLOSING);
    world_done(&w);
}

static void test_eof_with_incomplete_header(void)
{
    world_t w;
    world_default(&w);
    conn_t *c = new_conn(&w);
    send_str(c, "PUS");
    conn_eof(c);
    expect_out(c, "");
    ASSERT_EQ(c->state, CONN_CLOSING);
    world_done(&w);
}

static void test_eof_bpop_with_queued_message_is_served(void)   /* B1, C7 */
{
    world_t w;
    world_default(&w);
    conn_t *c = new_conn(&w), *p = new_conn(&w);
    send_str(p, "PUSH 1\r\nx\r\n");
    ASSERT_EQ(conn_input(c, "BPOP\r\n", 6), 0);
    conn_eof(c);
    expect_out(c, "MSG 1\r\nx\r\n");
    ASSERT_EQ(c->state, CONN_CLOSING);
    world_done(&w);
}

static void test_eof_bpop_on_empty_queue_does_not_park(void)   /* C7, C8 */
{
    world_t w;
    world_default(&w);
    conn_t *c = new_conn(&w), *p = new_conn(&w);
    ASSERT_EQ(conn_input(c, "BPOP\r\n", 6), 0);
    conn_eof(c);
    ASSERT_EQ(c->state, CONN_CLOSING);
    ASSERT_EQ(broker_waiting(w.broker), 0);

    send_str(p, "PUSH 1\r\nx\r\n");   /* so the message is queued, not lost */
    ASSERT_EQ(broker_len(w.broker), 1);
    expect_out(c, "");
    world_done(&w);
}

static void test_eof_while_waiting_cancels_the_wait(void)   /* C8 */
{
    world_t w;
    world_default(&w);
    conn_t *c = new_conn(&w), *p = new_conn(&w);
    send_str(c, "BPOP\r\nPOP\r\n");
    ASSERT_EQ(c->state, CONN_WAITING);
    conn_eof(c);
    ASSERT_EQ(c->state, CONN_CLOSING);
    ASSERT_EQ(broker_waiting(w.broker), 0);
    ASSERT_EQ(buf_len(&c->in), 0);   /* the buffered POP is discarded */
    app_check_invariants(&w.app);

    send_str(p, "PUSH 1\r\nx\r\n");
    ASSERT_EQ(broker_len(w.broker), 1);
    world_done(&w);
}

/* ---- limits and memory --------------------------------------------------- */

static void test_output_limit_closes_connection(void)   /* W2 */
{
    world_t w;
    world_init(&w, 16, 1024, 256, 1024, 100);   /* out_limit 100 bytes */
    conn_t *p = new_conn(&w), *slow = new_conn(&w);
    char payload[50];
    memset(payload, 'x', sizeof payload);
    char cmd[80];
    int n = sprintf(cmd, "PUSH 50\r\n");
    memcpy(cmd + n, payload, 50);
    memcpy(cmd + n + 50, "\r\n", 2);
    for (int i = 0; i < 4; i++)
        send_bytes(p, cmd, (size_t)n + 52);
    expect_out(p, "OK\r\nOK\r\nOK\r\nOK\r\n");

    /* Each reply is 4 + 50 + 2 = 56 bytes, and nobody drains `out`. */
    send_str(slow, "POP\r\nPOP\r\nPOP\r\n");
    ASSERT_EQ(slow->state, CONN_CLOSED);
    ASSERT_EQ(broker_len(w.broker), 2);   /* the third POP was never executed */
    world_done(&w);
}

static void test_inflight_limit_rejects_with_server_busy(void)   /* M2, M4 */
{
    world_t w;
    world_init(&w, 16, 1024, 200, 250, 64 * 1024);   /* 250 bytes in progress at most */
    conn_t *a = new_conn(&w), *b = new_conn(&w), *c = new_conn(&w);

    send_str(a, "PUSH 200\r\nabc");   /* header seen, body incomplete: 200 reserved */
    ASSERT_EQ(w.app.inflight.used, 200);

    send_str(b, "PUSH 100\r\n");      /* 200 + 100 > 250 */
    expect_out(b, "ERR server busy\r\n");
    ASSERT_EQ(b->state, CONN_CLOSING);
    ASSERT_EQ(w.app.inflight.used, 200);

    send_str(c, "PUSH 50\r\n");       /* 200 + 50 fits */
    ASSERT_EQ(w.app.inflight.used, 250);

    conn_fail(a);                      /* a disconnects mid-body */
    ASSERT_EQ(w.app.inflight.used, 50);
    conn_fail(c);
    ASSERT_EQ(w.app.inflight.used, 0);
    world_done(&w);
}

static void test_allocation_failure_closes_only_that_connection(void)   /* M3, E4 */
{
    world_t w;
    world_default(&w);
    conn_t *bad = new_conn(&w), *good = new_conn(&w);
    ASSERT_EQ(conn_input(bad, "PUSH 5\r\n", 8), 0);
    mq_alloc_fail_in = 0;   /* the message allocation fails */
    conn_run(bad);
    expect_out(bad, "ERR out of memory\r\n");
    ASSERT_EQ(bad->state, CONN_CLOSING);
    ASSERT_EQ(w.app.inflight.used, 0);

    send_str(good, "PUSH 1\r\nx\r\nPOP\r\n");   /* the server carries on */
    expect_out(good, "OK\r\nMSG 1\r\nx\r\n");
    world_done(&w);
}

static void test_output_allocation_failure_closes_connection(void)   /* E4 */
{
    world_t w;
    world_default(&w);
    conn_t *c = new_conn(&w);
    ASSERT_EQ(conn_input(c, "POP\r\n", 5), 0);
    mq_alloc_fail_in = 0;   /* growing `out` for the reply fails */
    conn_run(c);
    ASSERT_EQ(c->state, CONN_CLOSED);
    world_done(&w);
}

/* ---- shutdown and state machine ----------------------------------------- */

static void test_shutdown_answers_waiters_and_closes_everything(void)   /* S3, S4 */
{
    world_t w;
    world_default(&w);
    conn_t *waiter = new_conn(&w), *idle = new_conn(&w), *partial = new_conn(&w);
    send_str(waiter, "BPOP\r\n");
    send_str(partial, "PUSH 10\r\nabc");
    send_str(idle, "POP\r\n");   /* a reply the server already produced */

    conn_begin_shutdown(waiter);
    conn_begin_shutdown(idle);
    conn_begin_shutdown(partial);

    expect_out(waiter, "ERR shutting down\r\n");
    ASSERT_EQ(waiter->state, CONN_CLOSING);
    ASSERT_EQ(broker_waiting(w.broker), 0);
    expect_out(idle, "EMPTY\r\n");   /* already-executed replies are kept (S3) */
    ASSERT_EQ(idle->state, CONN_CLOSING);
    expect_out(partial, "");
    ASSERT_EQ(partial->state, CONN_CLOSING);
    ASSERT_EQ(w.app.inflight.used, 0);
    app_check_invariants(&w.app);
    world_done(&w);
}

static void test_shutdown_drops_unexecuted_input(void)   /* S3 */
{
    world_t w;
    world_default(&w);
    conn_t *c = new_conn(&w), *p = new_conn(&w);
    send_str(c, "BPOP\r\nPUSH 1\r\nz\r\n");   /* the PUSH waits behind the BPOP */
    conn_begin_shutdown(c);
    send_str(p, "PUSH 1\r\nx\r\n");           /* nobody is waiting any more */
    ASSERT_EQ(broker_len(w.broker), 1);       /* and c's buffered PUSH never ran */
    ASSERT_EQ(buf_len(&c->in), 0);
    world_done(&w);
}

static void test_closing_connection_ignores_more_input(void)
{
    world_t w;
    world_default(&w);
    conn_t *c = new_conn(&w);
    send_str(c, "QUIT\r\n");
    expect_out(c, "OK\r\n");
    send_str(c, "PUSH 1\r\nx\r\n");
    ASSERT_EQ(broker_len(w.broker), 0);
    expect_out(c, "");
    world_done(&w);
}

static void test_fail_is_idempotent_and_deferred(void)
{
    world_t w;
    world_default(&w);
    conn_t *c = new_conn(&w);
    conn_fail(c);
    conn_fail(c);
    ASSERT_EQ(c->state, CONN_CLOSED);
    ASSERT_EQ(w.app.nconns, 1);   /* still allocated until the server reaps it */
    conn_t *r = app_pop_closed(&w.app);
    ASSERT(r == c);
    ASSERT(app_pop_closed(&w.app) == NULL);
    conn_destroy(r);
    ASSERT_EQ(w.app.nconns, 0);
    world_done(&w);
}

static void test_failed_connection_leaves_pending_list(void)
{
    world_t w;
    world_default(&w);
    conn_t *consumer = new_conn(&w), *p = new_conn(&w);
    send_str(consumer, "BPOP\r\nPOP\r\n");
    send_str(p, "PUSH 1\r\nx\r\n");
    ASSERT(dlist_linked(&consumer->pending_node));
    conn_fail(consumer);   /* e.g. a socket error before the pending run */
    ASSERT(!dlist_linked(&consumer->pending_node));
    run_pending(&w);       /* must not touch it */
    world_done(&w);
}

int main(void)
{
    puts("test_conn");
    RUN(test_push_pop);
    RUN(test_payload_with_crlf_and_nul_round_trips);
    RUN(test_queue_survives_connections);
    RUN(test_pipelined_commands_reply_in_order);
    RUN(test_message_count_limit);
    RUN(test_byte_limit);
    RUN(test_unknown_command_keeps_connection_open);
    RUN(test_framing_error_closes_after_error_reply);
    RUN(test_quit);
    RUN(test_bpop_takes_queued_message);
    RUN(test_bpop_parks_and_push_hands_off);
    RUN(test_waiters_served_in_fifo_order);
    RUN(test_pop_does_not_take_from_waiters);
    RUN(test_input_while_waiting_is_buffered_then_run);
    RUN(test_waiting_connection_can_be_woken_into_another_bpop);
    RUN(test_failed_waiter_is_removed_from_waiter_list);
    RUN(test_message_is_queued_when_only_waiter_failed);
    RUN(test_eof_answers_complete_commands_then_closes);
    RUN(test_eof_in_the_middle_of_a_command_executes_nothing);
    RUN(test_eof_with_incomplete_header);
    RUN(test_eof_bpop_with_queued_message_is_served);
    RUN(test_eof_bpop_on_empty_queue_does_not_park);
    RUN(test_eof_while_waiting_cancels_the_wait);
    RUN(test_output_limit_closes_connection);
    RUN(test_inflight_limit_rejects_with_server_busy);
    RUN(test_allocation_failure_closes_only_that_connection);
    RUN(test_output_allocation_failure_closes_connection);
    RUN(test_shutdown_answers_waiters_and_closes_everything);
    RUN(test_shutdown_drops_unexecuted_input);
    RUN(test_closing_connection_ignores_more_input);
    RUN(test_fail_is_idempotent_and_deferred);
    RUN(test_failed_connection_leaves_pending_list);
    puts("ok");
    return 0;
}
