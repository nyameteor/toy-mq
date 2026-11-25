#include "mqtest.h"
#include "parser.h"

typedef struct {
    inflight_t inflight;
    parser_t   p;
    buf_t      in;
} fixture_t;

static void fx_init(fixture_t *f, size_t max_message_size, size_t max_inflight)
{
    f->inflight.used = 0;
    f->inflight.max = max_inflight;
    parser_init(&f->p, &f->inflight, max_message_size);
    buf_init(&f->in);
}

static void fx_done(fixture_t *f)
{
    parser_abort(&f->p);
    buf_free(&f->in);
    ASSERT_EQ(f->inflight.used, 0);   /* M4: nothing stays reserved */
}

static void feed(fixture_t *f, const char *s)
{
    ASSERT_EQ(buf_append(&f->in, s, strlen(s)), 0);
}

static parse_status_t next(fixture_t *f, command_t *cmd)
{
    memset(cmd, 0, sizeof *cmd);
    return parser_next(&f->p, &f->in, cmd);
}

static void expect_cmd(fixture_t *f, cmd_kind_t kind)
{
    command_t cmd;
    ASSERT_EQ(next(f, &cmd), PARSE_COMMAND);
    ASSERT_EQ(cmd.kind, kind);
    ASSERT(cmd.msg == NULL);
}

static void expect_push(fixture_t *f, const void *data, size_t n)
{
    command_t cmd;
    ASSERT_EQ(next(f, &cmd), PARSE_COMMAND);
    ASSERT_EQ(cmd.kind, CMD_PUSH);
    ASSERT(cmd.msg != NULL);
    ASSERT_EQ(cmd.msg->len, n);
    ASSERT_MEM_EQ(cmd.msg->data, data, n);
    msg_free(cmd.msg);
}

static void expect_more(fixture_t *f)
{
    command_t cmd;
    ASSERT_EQ(next(f, &cmd), PARSE_MORE);
}

static void expect_bad(fixture_t *f, const char *err)
{
    command_t cmd;
    ASSERT_EQ(next(f, &cmd), PARSE_COMMAND);
    ASSERT_EQ(cmd.kind, CMD_BAD);
    ASSERT(strcmp(cmd.err, err) == 0);
}

static void expect_fatal(fixture_t *f, const char *err)
{
    command_t cmd;
    ASSERT_EQ(next(f, &cmd), PARSE_FATAL);
    ASSERT(strcmp(cmd.err, err) == 0);
}

static void test_simple_commands(void)
{
    fixture_t f;
    fx_init(&f, 1024, 4096);
    feed(&f, "POP\r\nBPOP\r\nQUIT\r\n");
    expect_cmd(&f, CMD_POP);
    expect_cmd(&f, CMD_BPOP);
    expect_cmd(&f, CMD_QUIT);
    expect_more(&f);
    fx_done(&f);
}

static void test_push(void)
{
    fixture_t f;
    fx_init(&f, 1024, 4096);
    feed(&f, "PUSH 5\r\nhello\r\n");
    expect_push(&f, "hello", 5);
    expect_more(&f);
    fx_done(&f);
}

static void test_bare_newlines_are_accepted(void)
{
    fixture_t f;
    fx_init(&f, 1024, 4096);
    feed(&f, "PUSH 2\nhi\nPOP\n");
    expect_push(&f, "hi", 2);
    expect_cmd(&f, CMD_POP);
    fx_done(&f);
}

static void test_binary_payload(void)
{
    fixture_t f;
    fx_init(&f, 1024, 4096);
    static const char body[] = "a\r\nb\0c\r\n";   /* CRLF and NUL inside the payload */
    ASSERT_EQ(buf_append(&f.in, "PUSH 8\r\n", 8), 0);
    ASSERT_EQ(buf_append(&f.in, body, 8), 0);
    ASSERT_EQ(buf_append(&f.in, "\r\n", 2), 0);
    expect_push(&f, body, 8);
    fx_done(&f);
}

static void test_zero_length_payload(void)
{
    fixture_t f;
    fx_init(&f, 1024, 4096);
    feed(&f, "PUSH 0\r\n\r\n");
    expect_push(&f, "", 0);
    fx_done(&f);
}

static void test_pipelined_commands(void)   /* C5 */
{
    fixture_t f;
    fx_init(&f, 1024, 4096);
    feed(&f, "PUSH 1\r\na\r\nPOP\r\nPUSH 2\r\nbc\r\nBPOP\r\n");
    expect_push(&f, "a", 1);
    expect_cmd(&f, CMD_POP);
    expect_push(&f, "bc", 2);
    expect_cmd(&f, CMD_BPOP);
    expect_more(&f);
    fx_done(&f);
}

/* Feeding the same stream one byte at a time must give the same commands (C5). */
static void test_byte_at_a_time(void)
{
    static const char stream[] = "PUSH 5\r\nhello\r\nPOP\r\nPUSH 3\nabc\nBPOP\r\nQUIT\r\n";
    fixture_t f;
    fx_init(&f, 1024, 4096);

    int seen = 0;
    for (size_t i = 0; i < sizeof stream - 1; i++) {
        ASSERT_EQ(buf_append(&f.in, &stream[i], 1), 0);
        for (;;) {
            command_t cmd;
            parse_status_t st = next(&f, &cmd);
            if (st == PARSE_MORE)
                break;
            ASSERT_EQ(st, PARSE_COMMAND);
            switch (seen++) {
            case 0: ASSERT_EQ(cmd.kind, CMD_PUSH); ASSERT_MEM_EQ(cmd.msg->data, "hello", 5); break;
            case 1: ASSERT_EQ(cmd.kind, CMD_POP); break;
            case 2: ASSERT_EQ(cmd.kind, CMD_PUSH); ASSERT_MEM_EQ(cmd.msg->data, "abc", 3); break;
            case 3: ASSERT_EQ(cmd.kind, CMD_BPOP); break;
            case 4: ASSERT_EQ(cmd.kind, CMD_QUIT); break;
            default: ASSERT(0);
            }
            if (cmd.msg)
                msg_free(cmd.msg);
        }
    }
    ASSERT_EQ(seen, 5);
    ASSERT_EQ(buf_len(&f.in), 0);
    fx_done(&f);
}

static void test_split_at_every_boundary(void)
{
    static const char stream[] = "PUSH 4\r\nab\r\n\r\nPOP\r\n";
    size_t total = sizeof stream - 1;
    for (size_t cut = 0; cut <= total; cut++) {
        fixture_t f;
        fx_init(&f, 1024, 4096);
        ASSERT_EQ(buf_append(&f.in, stream, cut), 0);
        command_t cmd;
        int got = 0;
        for (;;) {
            parse_status_t st = next(&f, &cmd);
            if (st != PARSE_COMMAND)
                break;
            got++;
            if (cmd.msg)
                msg_free(cmd.msg);
        }
        ASSERT_EQ(buf_append(&f.in, stream + cut, total - cut), 0);
        for (;;) {
            parse_status_t st = next(&f, &cmd);
            if (st != PARSE_COMMAND)
                break;
            got++;
            if (cmd.msg)
                msg_free(cmd.msg);
        }
        ASSERT_EQ(got, 2);
        fx_done(&f);
    }
}

static void test_unknown_and_bad_arguments_are_recoverable(void)   /* E2 */
{
    fixture_t f;
    fx_init(&f, 1024, 4096);
    feed(&f, "HELLO\r\nPOP 1\r\nquit\r\n\r\nPOP\r\n");
    expect_bad(&f, "unknown command");
    expect_bad(&f, "bad arguments");
    expect_bad(&f, "unknown command");   /* commands are case-sensitive */
    expect_bad(&f, "unknown command");   /* an empty line */
    expect_cmd(&f, CMD_POP);             /* and the stream is still framed */
    fx_done(&f);
}

static void test_bad_length_is_fatal(void)
{
    const char *bad[] = { "PUSH\r\n", "PUSH x\r\n", "PUSH -1\r\n", "PUSH 1 2\r\n",
                          "PUSH \r\n", "PUSH 1x\r\n", "PUSH  1\r\n" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        fixture_t f;
        fx_init(&f, 1024, 4096);
        feed(&f, bad[i]);
        expect_fatal(&f, "bad length");
        fx_done(&f);
    }
}

static void test_message_too_large_is_rejected_before_allocating(void)   /* M1 */
{
    fixture_t f;
    fx_init(&f, 100, 4096);
    feed(&f, "PUSH 101\r\n");
    long before = mq_live_allocs();
    expect_fatal(&f, "message too large");
    ASSERT_EQ(mq_live_allocs(), before);

    /* Enormous numbers must not overflow. */
    fixture_t g;
    fx_init(&g, 100, 4096);
    feed(&g, "PUSH 99999999999999999999999999999999\r\n");
    expect_fatal(&g, "message too large");
    fx_done(&g);
    fx_done(&f);
}

static void test_exact_maximum_size_is_accepted(void)
{
    fixture_t f;
    fx_init(&f, 4, 4096);
    feed(&f, "PUSH 4\r\nabcd\r\n");
    expect_push(&f, "abcd", 4);
    fx_done(&f);
}

static void test_line_too_long(void)   /* E1 */
{
    fixture_t f;
    fx_init(&f, 1024, 4096);
    char line[200];
    memset(line, 'A', sizeof line - 1);
    line[sizeof line - 1] = '\0';
    feed(&f, line);   /* no newline in sight */
    expect_fatal(&f, "line too long");
    fx_done(&f);

    /* A newline exists, but too far away. */
    fixture_t g;
    fx_init(&g, 1024, 4096);
    feed(&g, line);
    feed(&g, "\r\n");
    expect_fatal(&g, "line too long");
    fx_done(&g);
}

static void test_line_of_exactly_the_limit_is_accepted(void)
{
    fixture_t f;
    fx_init(&f, 1024, 4096);
    char line[PROTO_MAX_LINE + 3];
    memset(line, 'A', PROTO_MAX_LINE);
    memcpy(line + PROTO_MAX_LINE, "\r\n", 3);
    feed(&f, line);
    expect_bad(&f, "unknown command");   /* long, but a complete line */
    fx_done(&f);
}

static void test_bad_payload_terminator(void)
{
    fixture_t f;
    fx_init(&f, 1024, 4096);
    feed(&f, "PUSH 2\r\nhiXX");
    expect_fatal(&f, "bad payload terminator");
    fx_done(&f);

    fixture_t g;
    fx_init(&g, 1024, 4096);
    feed(&g, "PUSH 2\r\nhi\rX");
    expect_fatal(&g, "bad payload terminator");
    fx_done(&g);
}

static void test_reservation_lifecycle(void)   /* M2, M4 */
{
    fixture_t f;
    fx_init(&f, 100, 150);

    feed(&f, "PUSH 100\r\n");
    expect_more(&f);
    ASSERT_EQ(f.inflight.used, 100);   /* reserved once the header is accepted */
    ASSERT_EQ(parser_reserved(&f.p), 100);

    feed(&f, "0123456789");
    expect_more(&f);
    ASSERT_EQ(f.inflight.used, 100);   /* still reserved while incomplete */

    parser_abort(&f.p);                /* a disconnect mid-body */
    ASSERT_EQ(f.inflight.used, 0);
    ASSERT_EQ(parser_reserved(&f.p), 0);
    fx_done(&f);
}

static void test_reservation_released_on_completion(void)
{
    fixture_t f;
    fx_init(&f, 100, 150);
    feed(&f, "PUSH 3\r\nabc");
    expect_more(&f);
    ASSERT_EQ(f.inflight.used, 3);
    feed(&f, "\r\n");
    expect_push(&f, "abc", 3);
    ASSERT_EQ(f.inflight.used, 0);   /* complete: no longer in progress */
    fx_done(&f);
}

static void test_inflight_limit_is_shared_between_parsers(void)   /* M2 */
{
    inflight_t shared = { 0, 150 };
    parser_t a, b;
    buf_t ia, ib;
    parser_init(&a, &shared, 100);
    parser_init(&b, &shared, 100);
    buf_init(&ia);
    buf_init(&ib);
    command_t cmd;

    ASSERT_EQ(buf_append(&ia, "PUSH 100\r\n", 10), 0);
    ASSERT_EQ(parser_next(&a, &ia, &cmd), PARSE_MORE);
    ASSERT_EQ(shared.used, 100);

    ASSERT_EQ(buf_append(&ib, "PUSH 60\r\n", 9), 0);   /* 100 + 60 > 150 */
    long before = mq_live_allocs();
    ASSERT_EQ(parser_next(&b, &ib, &cmd), PARSE_FATAL);
    ASSERT(strcmp(cmd.err, "server busy") == 0);
    ASSERT_EQ(mq_live_allocs(), before);   /* nothing was allocated */
    ASSERT_EQ(shared.used, 100);           /* and nothing stays reserved */

    /* The rejected parser is dead. A fresh one with a smaller request fits
     * exactly: 100 + 50 == 150. */
    parser_init(&b, &shared, 100);
    buf_clear(&ib);
    ASSERT_EQ(buf_append(&ib, "PUSH 50\r\n", 9), 0);
    ASSERT_EQ(parser_next(&b, &ib, &cmd), PARSE_MORE);
    ASSERT_EQ(shared.used, 150);

    parser_abort(&a);
    parser_abort(&b);
    ASSERT_EQ(shared.used, 0);
    buf_free(&ia);
    buf_free(&ib);
}

static void test_allocation_failure(void)   /* M3, E4 */
{
    fixture_t f;
    fx_init(&f, 100, 4096);
    feed(&f, "PUSH 10\r\n");
    mq_alloc_fail_in = 0;
    expect_fatal(&f, "out of memory");
    ASSERT_EQ(f.inflight.used, 0);   /* the reservation was given back */
    fx_done(&f);
}

static void test_dead_parser_stays_dead(void)
{
    fixture_t f;
    fx_init(&f, 100, 4096);
    feed(&f, "PUSH x\r\n");
    expect_fatal(&f, "bad length");
    feed(&f, "POP\r\n");
    command_t cmd;
    ASSERT_EQ(next(&f, &cmd), PARSE_FATAL);   /* framing is lost for good */
    fx_done(&f);
}

int main(void)
{
    puts("test_parser");
    RUN(test_simple_commands);
    RUN(test_push);
    RUN(test_bare_newlines_are_accepted);
    RUN(test_binary_payload);
    RUN(test_zero_length_payload);
    RUN(test_pipelined_commands);
    RUN(test_byte_at_a_time);
    RUN(test_split_at_every_boundary);
    RUN(test_unknown_and_bad_arguments_are_recoverable);
    RUN(test_bad_length_is_fatal);
    RUN(test_message_too_large_is_rejected_before_allocating);
    RUN(test_exact_maximum_size_is_accepted);
    RUN(test_line_too_long);
    RUN(test_line_of_exactly_the_limit_is_accepted);
    RUN(test_bad_payload_terminator);
    RUN(test_reservation_lifecycle);
    RUN(test_reservation_released_on_completion);
    RUN(test_inflight_limit_is_shared_between_parsers);
    RUN(test_allocation_failure);
    RUN(test_dead_parser_stays_dead);
    puts("ok");
    return 0;
}
