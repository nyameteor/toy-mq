#include "parser.h"

#include <assert.h>
#include <string.h>

bool inflight_reserve(inflight_t *f, size_t n)
{
    if (n > f->max - f->used)
        return false;
    f->used += n;
    return true;
}

void inflight_release(inflight_t *f, size_t n)
{
    assert(n <= f->used);
    f->used -= n;
}

void parser_init(parser_t *p, inflight_t *inflight, size_t max_message_size)
{
    p->state = PS_HEADER;
    p->msg = NULL;
    p->filled = 0;
    p->reserved = 0;
    p->max_message_size = max_message_size;
    p->inflight = inflight;
}

void parser_abort(parser_t *p)
{
    if (p->msg) {
        msg_free(p->msg);
        p->msg = NULL;
    }
    if (p->reserved) {
        inflight_release(p->inflight, p->reserved);
        p->reserved = 0;
    }
    p->filled = 0;
    p->state = PS_DEAD;
}

size_t parser_reserved(const parser_t *p)
{
    return p->reserved;
}

static parse_status_t fatal(parser_t *p, command_t *out, const char *err)
{
    parser_abort(p);
    out->err = err;
    return PARSE_FATAL;
}

static parse_status_t bad(command_t *out, const char *err)
{
    out->kind = CMD_BAD;
    out->msg = NULL;
    out->err = err;
    return PARSE_COMMAND;
}

static parse_status_t simple(command_t *out, cmd_kind_t kind)
{
    out->kind = kind;
    out->msg = NULL;
    out->err = NULL;
    return PARSE_COMMAND;
}

/* Does the n-byte token at s equal the NUL-terminated word? */
static bool token_is(const unsigned char *s, size_t n, const char *word)
{
    return strlen(word) == n && memcmp(s, word, n) == 0;
}

/* Parses the digits of "PUSH <n>". Returns false if the text is not a plain
 * decimal number. Values above `limit` are reported through *too_large. */
static bool parse_length(const unsigned char *s, size_t n, size_t limit,
                         size_t *value, bool *too_large)
{
    if (n == 0)
        return false;
    for (size_t i = 0; i < n; i++)
        if (s[i] < '0' || s[i] > '9')
            return false;

    size_t v = 0;
    *too_large = false;
    for (size_t i = 0; i < n; i++) {
        size_t d = (size_t)(s[i] - '0');
        /* Reject if v * 10 + d would pass limit. v <= limit always holds here,
         * so none of this can overflow. */
        if (v > limit / 10 || (v == limit / 10 && d > limit % 10)) {
            *too_large = true;
            return true;
        }
        v = v * 10 + d;
    }
    *value = v;
    return true;
}

/* Header state: look for a complete line. */
static parse_status_t parse_header(parser_t *p, buf_t *in, command_t *out)
{
    const unsigned char *data = buf_ptr(in);
    size_t avail = buf_len(in);

    /* A line is at most PROTO_MAX_LINE bytes plus "\r\n". */
    size_t window = PROTO_MAX_LINE + 2;
    const unsigned char *nl = memchr(data, '\n', avail < window ? avail : window);
    if (!nl) {
        if (avail >= window)
            return fatal(p, out, "line too long");
        return PARSE_MORE;
    }

    size_t line_len = (size_t)(nl - data);   /* without the '\n' */
    size_t consumed = line_len + 1;
    if (line_len > 0 && data[line_len - 1] == '\r')
        line_len--;
    if (line_len > PROTO_MAX_LINE)
        return fatal(p, out, "line too long");

    /* Split into the command word and at most one argument. Only a single space
     * separates tokens. */
    const unsigned char *word = data;
    size_t word_len = line_len;
    const unsigned char *arg = NULL;
    size_t arg_len = 0;
    bool extra = false;

    const unsigned char *sp = memchr(data, ' ', line_len);
    if (sp) {
        word_len = (size_t)(sp - data);
        arg = sp + 1;
        arg_len = line_len - word_len - 1;
        if (memchr(arg, ' ', arg_len))
            extra = true;
    }

    if (token_is(word, word_len, "PUSH")) {
        size_t n = 0;
        bool too_large = false;
        if (!arg || extra ||
            !parse_length(arg, arg_len, p->max_message_size, &n, &too_large))
            return fatal(p, out, "bad length");
        if (too_large)
            return fatal(p, out, "message too large");

        /* The declared size is valid. Reserve before allocating (M1, M2). */
        if (!inflight_reserve(p->inflight, n))
            return fatal(p, out, "server busy");
        msg_t *m = msg_new(n);
        if (!m) {
            inflight_release(p->inflight, n);
            return fatal(p, out, "out of memory");
        }
        p->msg = m;
        p->reserved = n;
        p->filled = 0;
        p->state = PS_BODY;
        buf_consume(in, consumed);
        return PARSE_MORE;   /* the caller loops: the body follows */
    }

    parse_status_t st;
    if (token_is(word, word_len, "POP"))
        st = (arg ? bad(out, "bad arguments") : simple(out, CMD_POP));
    else if (token_is(word, word_len, "BPOP"))
        st = (arg ? bad(out, "bad arguments") : simple(out, CMD_BPOP));
    else if (token_is(word, word_len, "QUIT"))
        st = (arg ? bad(out, "bad arguments") : simple(out, CMD_QUIT));
    else
        st = bad(out, "unknown command");

    buf_consume(in, consumed);
    return st;
}

/* Body state: copy payload bytes straight into the message. */
static parse_status_t parse_body(parser_t *p, buf_t *in)
{
    size_t want = p->msg->len - p->filled;
    size_t take = buf_len(in) < want ? buf_len(in) : want;
    if (take) {
        memcpy(p->msg->data + p->filled, buf_ptr(in), take);
        p->filled += take;
        buf_consume(in, take);
    }
    if (p->filled < p->msg->len)
        return PARSE_MORE;
    p->state = PS_TERM;
    return PARSE_MORE;
}

/* Terminator state: "\r\n", or a bare "\n". */
static parse_status_t parse_term(parser_t *p, buf_t *in, command_t *out)
{
    const unsigned char *d = buf_ptr(in);
    size_t avail = buf_len(in);
    size_t used;

    if (avail == 0)
        return PARSE_MORE;
    if (d[0] == '\n') {
        used = 1;
    } else if (d[0] == '\r') {
        if (avail < 2)
            return PARSE_MORE;
        if (d[1] != '\n')
            return fatal(p, out, "bad payload terminator");
        used = 2;
    } else {
        return fatal(p, out, "bad payload terminator");
    }
    buf_consume(in, used);

    /* The message is complete. Its bytes are no longer "in progress": the
     * caller queues it, hands it off, or frees it. */
    out->kind = CMD_PUSH;
    out->msg = p->msg;
    out->err = NULL;
    inflight_release(p->inflight, p->reserved);
    p->msg = NULL;
    p->reserved = 0;
    p->filled = 0;
    p->state = PS_HEADER;
    return PARSE_COMMAND;
}

parse_status_t parser_next(parser_t *p, buf_t *in, command_t *out)
{
    for (;;) {
        parse_status_t st;
        switch (p->state) {
        case PS_HEADER:
            if (buf_len(in) == 0)
                return PARSE_MORE;
            st = parse_header(p, in, out);
            if (st != PARSE_MORE)
                return st;
            /* A PUSH header was accepted: continue with the body. */
            if (p->state == PS_HEADER)
                return PARSE_MORE;
            break;
        case PS_BODY:
            parse_body(p, in);
            if (p->state == PS_BODY)
                return PARSE_MORE;
            break;
        case PS_TERM:
            return parse_term(p, in, out);
        case PS_DEAD:
        default:
            out->err = "protocol error";
            return PARSE_FATAL;
        }
    }
}
