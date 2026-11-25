#include "broker.h"
#include "mqtest.h"

static msg_t *make(const char *s)
{
    size_t n = strlen(s);
    msg_t *m = msg_new(n);
    ASSERT(m != NULL);
    memcpy(m->data, s, n);
    return m;
}

static void expect_msg(msg_t *m, const char *s)
{
    ASSERT(m != NULL);
    ASSERT_EQ(m->len, strlen(s));
    ASSERT_MEM_EQ(m->data, s, m->len);
    msg_free(m);
}

static void test_fifo(void)   /* Q1 */
{
    broker_t *b = broker_new(10, 1000);
    waiter_t *w = NULL;
    ASSERT_EQ(broker_push(b, make("a"), &w), BROKER_QUEUED);
    ASSERT_EQ(broker_push(b, make("bb"), &w), BROKER_QUEUED);
    expect_msg(broker_pop(b), "a");
    ASSERT_EQ(broker_push(b, make("ccc"), &w), BROKER_QUEUED);
    expect_msg(broker_pop(b), "bb");
    expect_msg(broker_pop(b), "ccc");
    ASSERT(broker_pop(b) == NULL);
    broker_check_invariants(b);
    broker_free(b);
}

static void test_message_limit(void)   /* Q2 */
{
    broker_t *b = broker_new(3, 1000);
    waiter_t *w = NULL;
    for (int i = 0; i < 3; i++)
        ASSERT_EQ(broker_push(b, make("x"), &w), BROKER_QUEUED);

    msg_t *extra = make("y");
    ASSERT_EQ(broker_push(b, extra, &w), BROKER_FULL);
    ASSERT_EQ(broker_len(b), 3);
    msg_free(extra);   /* on FULL the caller keeps the message */

    expect_msg(broker_pop(b), "x");
    ASSERT_EQ(broker_push(b, make("z"), &w), BROKER_QUEUED);   /* room again */
    broker_check_invariants(b);
    while (broker_len(b))
        msg_free(broker_pop(b));
    broker_free(b);
}

static void test_byte_limit(void)   /* Q5 */
{
    broker_t *b = broker_new(100, 10);
    waiter_t *w = NULL;
    ASSERT_EQ(broker_push(b, make("123456"), &w), BROKER_QUEUED);
    ASSERT_EQ(broker_bytes(b), 6);

    msg_t *big = make("12345");   /* 6 + 5 > 10 */
    ASSERT_EQ(broker_push(b, big, &w), BROKER_FULL);
    ASSERT_EQ(broker_bytes(b), 6);
    ASSERT_EQ(broker_len(b), 1);

    msg_t *fits = make("1234");   /* 6 + 4 == 10 */
    ASSERT_EQ(broker_push(b, fits, &w), BROKER_QUEUED);
    ASSERT_EQ(broker_bytes(b), 10);

    msg_free(big);
    expect_msg(broker_pop(b), "123456");
    ASSERT_EQ(broker_bytes(b), 4);
    expect_msg(broker_pop(b), "1234");
    ASSERT_EQ(broker_bytes(b), 0);   /* back to zero once drained */
    broker_check_invariants(b);
    broker_free(b);
}

static void test_message_larger_than_byte_limit_never_queues(void)
{
    broker_t *b = broker_new(100, 4);
    waiter_t *w = NULL;
    msg_t *m = make("12345");
    ASSERT_EQ(broker_push(b, m, &w), BROKER_FULL);
    msg_free(m);
    broker_free(b);
}

static void test_zero_length_message(void)
{
    broker_t *b = broker_new(2, 10);
    waiter_t *w = NULL;
    ASSERT_EQ(broker_push(b, make(""), &w), BROKER_QUEUED);
    ASSERT_EQ(broker_bytes(b), 0);
    expect_msg(broker_pop(b), "");
    broker_free(b);
}

static void test_waiters_are_served_fifo(void)   /* B3 */
{
    broker_t *b = broker_new(10, 1000);
    waiter_t a, bb, c;
    waiter_init(&a, &a);
    waiter_init(&bb, &bb);
    waiter_init(&c, &c);

    ASSERT(broker_pop_or_wait(b, &a) == NULL);
    ASSERT(broker_pop_or_wait(b, &bb) == NULL);
    ASSERT(broker_pop_or_wait(b, &c) == NULL);
    ASSERT_EQ(broker_waiting(b), 3);
    broker_check_invariants(b);

    waiter_t *got = NULL;
    msg_t *m1 = make("1"), *m2 = make("2"), *m3 = make("3");
    ASSERT_EQ(broker_push(b, m1, &got), BROKER_HANDOFF);
    ASSERT(got == &a);
    ASSERT_EQ(broker_push(b, m2, &got), BROKER_HANDOFF);
    ASSERT(got == &bb);
    ASSERT_EQ(broker_push(b, m3, &got), BROKER_HANDOFF);
    ASSERT(got == &c);
    ASSERT_EQ(broker_waiting(b), 0);
    msg_free(m1);
    msg_free(m2);
    msg_free(m3);
    broker_free(b);
}

static void test_handoff_does_not_queue(void)   /* B4, B5 */
{
    broker_t *b = broker_new(1, 10);
    waiter_t w;
    waiter_init(&w, &w);
    ASSERT(broker_pop_or_wait(b, &w) == NULL);

    waiter_t *got = NULL;
    msg_t *m = make("hello");
    ASSERT_EQ(broker_push(b, m, &got), BROKER_HANDOFF);
    ASSERT_EQ(broker_len(b), 0);
    ASSERT_EQ(broker_bytes(b), 0);
    ASSERT(broker_pop(b) == NULL);   /* POP never sees a message meant for a waiter */
    msg_free(m);
    broker_free(b);
}

static void test_handoff_ignores_queue_limits(void)
{
    /* A message too big for the queue can still go straight to a waiter. */
    broker_t *b = broker_new(1, 2);
    waiter_t w;
    waiter_init(&w, &w);
    ASSERT(broker_pop_or_wait(b, &w) == NULL);
    waiter_t *got = NULL;
    msg_t *m = make("too big for the queue");
    ASSERT_EQ(broker_push(b, m, &got), BROKER_HANDOFF);
    msg_free(m);
    broker_free(b);
}

static void test_pop_or_wait_takes_queued_message(void)   /* B1 */
{
    broker_t *b = broker_new(10, 100);
    waiter_t *got = NULL;
    waiter_t w;
    waiter_init(&w, &w);
    ASSERT_EQ(broker_push(b, make("a"), &got), BROKER_QUEUED);
    expect_msg(broker_pop_or_wait(b, &w), "a");
    ASSERT_EQ(broker_waiting(b), 0);   /* it did not park */
    broker_free(b);
}

static void test_cancel_wait(void)   /* B7 */
{
    broker_t *b = broker_new(10, 100);
    waiter_t a, bb;
    waiter_init(&a, &a);
    waiter_init(&bb, &bb);
    ASSERT(broker_pop_or_wait(b, &a) == NULL);
    ASSERT(broker_pop_or_wait(b, &bb) == NULL);

    broker_cancel_wait(b, &a);
    broker_cancel_wait(b, &a);   /* harmless the second time */
    ASSERT_EQ(broker_waiting(b), 1);
    broker_check_invariants(b);

    waiter_t *got = NULL;
    msg_t *m = make("x");
    ASSERT_EQ(broker_push(b, m, &got), BROKER_HANDOFF);
    ASSERT(got == &bb);   /* the cancelled waiter was skipped */
    msg_free(m);

    broker_cancel_wait(b, &bb);   /* not waiting any more: no effect */
    broker_free(b);
}

static void test_cancelled_waiter_message_is_queued(void)
{
    broker_t *b = broker_new(10, 100);
    waiter_t a;
    waiter_init(&a, &a);
    ASSERT(broker_pop_or_wait(b, &a) == NULL);
    broker_cancel_wait(b, &a);

    waiter_t *got = NULL;
    ASSERT_EQ(broker_push(b, make("x"), &got), BROKER_QUEUED);
    expect_msg(broker_pop(b), "x");
    broker_free(b);
}

static void test_free_with_queued_messages(void)
{
    broker_t *b = broker_new(10, 100);
    waiter_t *w = NULL;
    for (int i = 0; i < 5; i++)
        ASSERT_EQ(broker_push(b, make("data"), &w), BROKER_QUEUED);
    broker_free(b);   /* the harness checks nothing leaks */
}

static void test_invalid_limits(void)
{
    ASSERT(broker_new(0, 10) == NULL);
    ASSERT(broker_new(10, 0) == NULL);
}

int main(void)
{
    puts("test_broker");
    RUN(test_fifo);
    RUN(test_message_limit);
    RUN(test_byte_limit);
    RUN(test_message_larger_than_byte_limit_never_queues);
    RUN(test_zero_length_message);
    RUN(test_waiters_are_served_fifo);
    RUN(test_handoff_does_not_queue);
    RUN(test_handoff_ignores_queue_limits);
    RUN(test_pop_or_wait_takes_queued_message);
    RUN(test_cancel_wait);
    RUN(test_cancelled_waiter_message_is_queued);
    RUN(test_free_with_queued_messages);
    RUN(test_invalid_limits);
    puts("ok");
    return 0;
}
