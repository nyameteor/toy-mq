/* Protocol framing: bytes in, commands out. No I/O.
 *
 * The parser reads header lines and, for PUSH, the payload. It validates the
 * declared payload size, reserves its bytes against the shared in-progress
 * limit, allocates the message, and fills it as bytes arrive (spec rules M1-M5).
 * See docs/protocol.md for the wire format. */
#ifndef MQ_PARSER_H
#define MQ_PARSER_H

#include <stdbool.h>
#include <stddef.h>

#include "broker.h"
#include "buf.h"

#define PROTO_MAX_LINE 64   /* header line length, without the line terminator */

/* Payload bytes reserved by incomplete PUSH requests, across all connections. */
typedef struct {
    size_t used;
    size_t max;
} inflight_t;

bool inflight_reserve(inflight_t *f, size_t n);   /* false if it would pass max */
void inflight_release(inflight_t *f, size_t n);

typedef enum { CMD_PUSH, CMD_POP, CMD_BPOP, CMD_QUIT, CMD_BAD } cmd_kind_t;

typedef struct {
    cmd_kind_t  kind;
    msg_t      *msg;   /* CMD_PUSH: complete message, ownership passes to the caller */
    const char *err;   /* CMD_BAD, or PARSE_FATAL: text for "ERR <text>" */
} command_t;

typedef enum {
    PARSE_MORE,      /* need more input */
    PARSE_COMMAND,   /* *out holds a command (including CMD_BAD, which is recoverable) */
    PARSE_FATAL      /* framing is lost: send out->err, then close the connection */
} parse_status_t;

typedef enum { PS_HEADER, PS_BODY, PS_TERM, PS_DEAD } parser_state_t;

typedef struct {
    parser_state_t state;
    msg_t         *msg;        /* message being filled, owned by the parser */
    size_t         filled;
    size_t         reserved;   /* bytes currently reserved for msg */
    size_t         max_message_size;
    inflight_t    *inflight;
} parser_t;

void parser_init(parser_t *p, inflight_t *inflight, size_t max_message_size);

/* Consumes bytes from `in` and returns at most one command. */
parse_status_t parser_next(parser_t *p, buf_t *in, command_t *out);

/* Frees a partial message and releases its reservation. Safe to call at any
 * time and more than once. Leaves the parser dead. */
void parser_abort(parser_t *p);

size_t parser_reserved(const parser_t *p);

#endif
