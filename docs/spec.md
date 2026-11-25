# Spec

The behavior spec for the `toy-mq` broker: what the process does, how its parts fit together, and the rules each part must follow. It is the primary reference for what the system is supposed to do.

Related documents:

- [Design](design.md): the contract (semantics), goals, and the reasons behind the main choices.
- [Protocol](protocol.md): the wire format.
- [Testing](testing.md): how the rules below are tested.
- [Roadmap](../ROADMAP.md) and [TODO](../TODO.md): what is deferred and what is next.

Rules are numbered by area (`Q1`, `C3`, `B2`, ...) so tests, code comments, and review notes can refer to them. When a rule changes, update the tests that cite it.

## Scope

In scope:

- One broker process: TCP, a single-threaded `epoll` event loop (level-triggered), non-blocking I/O.
- One in-memory FIFO queue shared by all connections, bounded by message count and by payload bytes.
- Commands `PUSH`, `POP`, `BPOP`, `QUIT`.
- Many concurrent client connections, each with an explicit state machine.
- Explicit limits on message size, queue size, in-progress requests, connections, and per-connection buffers.
- Graceful shutdown on `SIGINT`/`SIGTERM`.

Out of scope for now (see [Roadmap](../ROADMAP.md)): `STATS`, `BPOP <ms>`, acks and redelivery, named queues, persistence, idle and slow-client timeouts, a global memory budget, more than one thread, a C client library.

## Structure

Three layers. Only the outer one calls into the OS.

| Layer | Responsibility | Knows about |
|---|---|---|
| Broker core | Queue, waiter list, queue limits, invariants. No I/O, no syscalls. | Messages and opaque waiter tokens. |
| Connection and protocol | Per-connection buffers, framing, command parsing, reply formatting, connection state, in-progress request accounting. | The broker core's API. |
| Server | `epoll` loop, `accept`, `read`/`write`, signals, configuration, process startup and shutdown. | Everything above. |

The `epoll` calls are used directly by the server layer. There is no backend interface, because there is only one backend.

Source layout:

```text
src/broker.[ch]    broker core
src/list.h         intrusive circular doubly-linked list
src/buf.[ch]       growable byte buffer
src/mem.[ch]       allocation wrapper (failure injection and leak counter for tests)
src/parser.[ch]    header and body framing, no I/O
src/conn.[ch]      connection state machine, buffers, reply formatting
src/server.[ch]    epoll loop, accept, signals
src/main.c         argument parsing, configuration checks, startup
```

## Interfaces

### Broker core

```c
/* One malloc per message. `next` links the message into the queue. */
typedef struct msg {
    struct msg *next;
    size_t len;
    unsigned char data[];   /* flexible array member */
} msg_t;

msg_t *msg_new(size_t len);                 /* NULL if memory ran out */
void   msg_free(msg_t *m);

/* A consumer parked by BPOP. The caller embeds one in its connection. */
typedef struct waiter {
    dlist_t node;
    void   *owner;
} waiter_t;

typedef struct broker broker_t;
typedef enum { BROKER_QUEUED, BROKER_HANDOFF, BROKER_FULL } push_result_t;

broker_t *broker_new(size_t max_messages, size_t max_bytes);
void      broker_free(broker_t *b);         /* frees queued messages */

/* BROKER_QUEUED:  the broker owns m.
 * BROKER_HANDOFF: *waiter is the longest-waiting consumer, already removed
 *                 from the waiter list. The caller passes m to it.
 * BROKER_FULL:    queueing m would exceed max_messages or max_bytes.
 *                 The caller keeps m. */
push_result_t broker_push(broker_t *b, msg_t *m, waiter_t **waiter);

/* POP: returns a message (caller owns it) or NULL if the queue is empty. */
msg_t *broker_pop(broker_t *b);

/* BPOP: returns a message, or NULL after appending w to the waiter list. */
msg_t *broker_pop_or_wait(broker_t *b, waiter_t *w);

/* Removes w from the waiter list if present. */
void   broker_cancel_wait(broker_t *b, waiter_t *w);

size_t broker_len(const broker_t *b);       /* queued messages */
size_t broker_bytes(const broker_t *b);     /* queued payload bytes */
size_t broker_waiting(const broker_t *b);   /* parked consumers */
void   broker_check_invariants(const broker_t *b);   /* asserts, debug builds */
```

Messages and waiters carry their own list links, so the core **never allocates after `broker_new`**: push, pop, and wait cannot fail for lack of memory. The core knows nothing about `max_message_size`, which belongs to the framing layer, and it never looks inside `waiter_t.owner`. The server stores its `conn_t *` there.

### Server

```text
mq-server [-a addr] [-p port] [-m max_connections] [-c max_queue_messages] [-b max_queue_bytes]
          [-s max_message_size] [-i max_inflight_bytes] [-o out_limit] [-t shutdown_timeout_ms]
```

| Option | Name | Default | Meaning |
|---|---|---|---|
| `-a` | `addr` | 127.0.0.1 | IPv4 address to listen on. |
| `-p` | `port` | 7878 | TCP port. `0` picks a free port. The server logs `mq-server: listening on ADDR:PORT` to stderr once it is ready. |
| `-m` | `max_connections` | 256 | Maximum simultaneous connections. |
| `-c` | `max_queue_messages` | 1024 | Queue length limit, in messages. |
| `-b` | `max_queue_bytes` | 64 MiB | Limit on the total payload bytes held by queued messages. |
| `-s` | `max_message_size` | 1 MiB | Largest accepted payload. |
| `-i` | `max_inflight_bytes` | 16 MiB | Limit on payload memory reserved by incomplete `PUSH` requests, across all connections. |
| `-o` | `out_limit` | 8 MiB | Output buffer limit per connection. |
| `-t` | `shutdown_timeout_ms` | 2000 | How long shutdown waits to flush output. |

The defaults are starting points. They are expected to be validated against the use cases and the tests, and tuned.

## Configuration and resource limits (G)

- **G1.** Every option except `-a` and `-p` takes a positive integer (`-p` accepts 0). Size options accept a `K`, `M`, or `G` suffix. An unknown option or an invalid value prints a message to stderr and exits with status 2.
- **G2.** These relations are checked at startup, with exit status 2 and a message on violation:
  - `max_message_size <= max_queue_bytes`, otherwise a maximum-size message could never be queued.
  - `max_message_size <= max_inflight_bytes`, otherwise a maximum-size message could never be received.
  - `out_limit >= max_message_size + 1 KiB`, so one maximum-size reply fits.
- **G3.** The server needs `max_connections` plus a small fixed number of fds (listening socket, `epoll`, `signalfd`, the spare fd of rule A3, and the standard streams). At startup it compares that with `RLIMIT_NOFILE` and exits with status 2 and a message naming both numbers if the limit is too low. It does not raise the limit on its own.
- **G4.** Memory used for message payloads and connection buffers is bounded as in the table below. There is no global memory budget. The configured limits are what an operator tunes.

| Memory | Bounded by | Rule |
|---|---|---|
| Queued payloads | `max_queue_bytes` and `max_queue_messages` | Q2, Q5 |
| Payloads of incomplete `PUSH` requests | `max_inflight_bytes` | M1–M4 |
| Per-connection input buffer | read budget (64 KiB) plus one header line, since bodies are read directly into the message | C4, B8 |
| Per-connection output buffer | `out_limit` | W2 |
| Connections | `max_connections` | A2 |

Worst case for payload and buffer memory is about `max_queue_bytes + max_inflight_bytes + max_connections × (input buffer + out_limit)`, plus per-message and per-connection overhead. With the defaults that is roughly 2 GiB, dominated by output buffers. Output buffers are not bounded in aggregate, because messages that leave the queue move into `out` buffers. Lower `-o` or `-m` to tighten it. Queue limits alone do not bound total memory, and the server does not rely on demand paging or overcommit as protection.

## Connection state machine

Each connection is a small state machine driven by events (readable, writable, error, hang-up). The event loop only translates OS events into calls on it. It is written as an explicit `enum` and a `switch`, not buried in callbacks.

```c
typedef enum { CONN_OPEN, CONN_WAITING, CONN_CLOSING, CONN_CLOSED } conn_state_t;
```

```text
                 ┌──────────── message handed off ─────────────┐
                 ▼                                             │
 accept ──▶ CONN_OPEN ──── BPOP, queue empty ────▶ CONN_WAITING
                 │                                      │
                 │ QUIT / protocol error / EOF /        │ EOF / error / shutdown
                 │ shutdown                             │  (broker_cancel_wait)
                 ▼                                      │
            CONN_CLOSING ─ out empty ─▶ CONN_CLOSED ◀────┘
                 ▲
 any state ──────┘ error, out > out_limit  (closed immediately)
```

Interest set per state:

| State | `epoll` interest | Why |
|---|---|---|
| `CONN_OPEN` | `EPOLLIN`, plus `EPOLLOUT` only if `out` is non-empty | `EPOLLOUT` with nothing to write makes the loop spin. |
| `CONN_WAITING` | `EPOLLIN` (input is buffered, not parsed) and `EPOLLRDHUP`, plus `EPOLLOUT` if needed | Watching the socket is what detects a waiter that disconnected. |
| `CONN_CLOSING` | `EPOLLOUT` only | Flush the remaining replies, then close. No more input is read. |

`EPOLLRDHUP` is requested only in `CONN_WAITING`. In `CONN_OPEN` an EOF is found by `read` returning 0, after the buffered commands have been handled (C7). `EPOLLERR` and `EPOLLHUP` are always reported.

`CONN_CLOSED` means the connection is finished and waits only to be reaped. A failing handler never frees the connection it is running on. It marks the connection `CONN_CLOSED`, removes it from the waiter and pending lists, and queues it on a closed list. The server frees it at the end of the loop iteration, so a later event for the same connection in the same `epoll_wait` batch cannot touch freed memory.

## Behavior

### Queue (Q)

- **Q1.** Messages leave the queue in the order they entered (FIFO dispatch).
- **Q2.** The queue holds at most `max_queue_messages` messages and at most `max_queue_bytes` payload bytes. It lives for the lifetime of the process, across client connections.
- **Q3.** Every message has exactly one owner at any time: the parser while it is being read, the queue while it waits, the connection's output buffer once it is dispatched. The owner frees it.
- **Q4.** Delivery is at-most-once. A message is removed from the queue when it is handed to a connection, and it is gone even if that client never reads it.
- **Q5.** A `PUSH` that would exceed `max_queue_messages` or `max_queue_bytes` gets `FULL` and queues nothing. `max_queue_bytes` counts payload bytes only. It does not include allocator overhead, connection buffers, or output buffers. A `PUSH` handed directly to a waiter (rule B4) is never queued, so it is not subject to these limits.

### Connections and reading (C)

- **C1.** All sockets are non-blocking (`accept4` with `SOCK_NONBLOCK | SOCK_CLOEXEC`). Nothing in the loop blocks except `epoll_wait`.
- **C2.** One loop iteration waits for events, handles each event, then processes the pending list (rule B6).
- **C3.** An idle server uses no CPU. `strace` shows it blocked in `epoll_wait`.
- **C4.** On readable, a connection reads until `EAGAIN` or until a per-event budget (64 KiB) is used. The rest waits for the next iteration, so one busy client cannot starve the others.
- **C5.** In `CONN_OPEN`, complete commands are parsed and handled in order. Replies are appended to `out`. A command may arrive in any number of pieces, and bytes after a complete command stay buffered for the next one.
- **C6.** A command whose reply cannot be completed yet (a `BPOP` that parks the connection) blocks later commands on that connection. They stay unparsed in `in`. Replies leave in command order.
- **C7.** EOF in `CONN_OPEN` (the client closed or half-closed its sending side) is the end of that client's input. The server handles the complete commands already buffered, in order, then moves to `CONN_CLOSING`, flushes the replies, and closes. A client that sends its commands and calls `shutdown(SHUT_WR)` still receives every reply. An incomplete command or payload at EOF is never executed: it is discarded and its partial message is freed (E3). A buffered `BPOP` that finds the queue empty is not parked: see C8.
- **C8.** EOF or an error in `CONN_WAITING` cancels the wait: the connection is removed from the waiter list, any buffered input is discarded, and the connection is closed. A `BPOP` that would park the connection after EOF has been seen (C7) is treated the same way. Why: an EOF from a waiter cannot be told apart from a full close, because TCP gives the same FIN for `shutdown(SHUT_WR)` and `close()`. After a full close the broker cannot detect the dead peer until a write fails, and that first write succeeds locally, so keeping the wait would hand a message to a client that is gone and lose it. A client that wants to wait for a message must keep its sending side open. A way to cancel and time out a wait explicitly is on the [Roadmap](../ROADMAP.md).
- **C9.** `ECONNRESET`, other socket errors, and `EPOLLERR` close the connection immediately in any state. A waiter is removed from the waiter list first.
- **C10.** `EINTR` is retried. `EAGAIN` and `EWOULDBLOCK` mean "wait for the next event".

### Writing (W)

- **W1.** After handling commands, the server writes `out` immediately (optimistic write). It enables `EPOLLOUT` only if bytes remain, and disables it once `out` is empty.
- **W2.** If `out` grows past `out_limit`, the connection is closed immediately. A consumer that never reads cannot make the broker use unbounded memory for that connection.
- **W3.** `SIGPIPE` is ignored (and `send` uses `MSG_NOSIGNAL`). `EPIPE` and `ECONNRESET` close the connection. They never crash the server.
- **W4.** A client that disconnects before reading a reply loses that message (Q4). The server stays up.

### BPOP and handoff (B)

- **B1.** If the queue is non-empty, `BPOP` behaves like `POP`.
- **B2.** On an empty queue, `BPOP` calls `broker_pop_or_wait(b, conn)` and the connection moves to `CONN_WAITING`. The connection stays in the event loop.
- **B3.** Waiters are served in FIFO order: a `PUSH` goes to the longest-waiting consumer.
- **B4.** A `PUSH` that returns `BROKER_HANDOFF` never enters the queue. The server appends `MSG ...` to the waiter's `out`, frees the message, moves the waiter to `CONN_OPEN`, and always puts it on the pending list, so that its reply is flushed and its buffered input (if any) is run. The pusher gets `OK`.
- **B5.** If any consumer is waiting, the queue is empty. Hence `POP` never takes a message meant for a waiter.
- **B6.** Pending connections are processed after the current event, never from inside another connection's handler. No handler runs re-entrantly. For a handed-off waiter, "processed" means: run buffered commands, flush `out`, and update the `epoll` interest set (`EPOLLOUT` is only set from there).
- **B7.** A waiter that closed or reset is removed from the waiter list (rules C8 and C9) before any later `PUSH`, so a later `PUSH` goes to the next waiter or into the queue. The server cannot know about a disconnect it has not yet been told about by the kernel. Such a message is lost under Q4.
- **B8.** In `CONN_WAITING`, bytes are read into `in` but not parsed, up to 64 KiB. Past that, the server stops asking for `EPOLLIN` and TCP flow control pushes back on the client. `EPOLLRDHUP`, `EPOLLERR`, and `EPOLLHUP` are still reported, so a disconnect is noticed.

### In-progress requests and memory (M)

- **M1.** After the parser has read a `PUSH <n>` header, it validates `n` against `max_message_size` before allocating anything. A larger `n` gets `ERR message too large` and closes the connection (E1).
- **M2.** For a valid `n`, the server reserves `n` bytes against `max_inflight_bytes`. If the reservation would exceed the limit, it replies `ERR server busy` and closes the connection (E1). No allocation is attempted.
- **M3.** With the reservation held, the server allocates the full `msg_t` for `n` bytes and fills it as bytes arrive. If the allocation fails, the server releases the reservation, replies `ERR out of memory`, and closes that connection. Queue and other connections are unaffected (E4).
- **M4.** A reservation is released exactly once: when the message is queued or handed off (the bytes are then accounted by the queue or by `out`), when the message is freed after `FULL`, or when the connection is closed for any reason with an incomplete request.
- **M5.** The server keeps a counter of reserved bytes. Every code path that allocates or frees a message body goes through the same reserve and release functions.

### Accepting connections (A)

- **A1.** On readable, the listening socket accepts in a loop until `EAGAIN`.
- **A2.** Past `max_connections`, the server accepts the connection, writes `ERR too many connections` if it can, and closes it. Existing connections are not disturbed.
- **A3.** On `EMFILE` or `ENFILE`, the server uses the reserve-fd trick: it closes a spare fd opened at startup, accepts and closes the pending connection, then reopens the spare. Without this, the pending connection keeps the listening socket readable and the loop spins.

### Errors (E)

- **E1.** A header line over the limit, a bad length, a payload over the limit, or a rejected reservation gets `ERR <text>`, then the connection moves to `CONN_CLOSING` (the server cannot tell where the next command begins).
- **E2.** An unknown command gets `ERR unknown command` and the connection stays open, because the header was framed correctly.
- **E3.** A client that disconnects in the middle of a command is dropped. A partial message is freed, its reservation released, and it is never queued.
- **E4.** An allocation failure anywhere closes at most the affected connection with `ERR out of memory` (when a reply is possible). Queue and connection state stay consistent, and the server keeps running.

### Shutdown and exit status (S)

- **S1.** `SIGINT` and `SIGTERM` are blocked at startup and read through a `signalfd` registered in the `epoll` set. There is no signal handler, so no signal can arrive between checking a flag and sleeping.
- **S2.** On the first signal the server begins shutdown. It closes the listening socket at once, so no new connections are accepted.
- **S3.** Commands already executed keep their replies in `out`. Commands that are buffered but not yet executed are discarded, and no new command is parsed.
- **S4.** A waiting connection is removed from the waiter list and its `BPOP` is answered with `ERR shutting down`. Every connection moves to `CONN_CLOSING`.
- **S5.** Queued messages are discarded. Shutdown is not a drain, and the broker has no persistence. The server logs the number of discarded messages to stderr.
- **S6.** The server keeps running the event loop to flush `out` buffers until every connection is closed or `shutdown_timeout_ms` has passed, measured with `CLOCK_MONOTONIC` and used as the `epoll_wait` timeout.
- **S7.** When the deadline passes, the remaining connections are closed and their unsent output is discarded. The server logs how many. This is a designed outcome, not an error.
- **S8.** A second `SIGINT` or `SIGTERM` during shutdown skips the remaining grace period and proceeds as in S7.
- **S9.** After shutdown, all fds are closed and all memory is freed. ASan and valgrind report no leaks.
- **S10.** Exit status: `0` after an orderly shutdown caused by `SIGINT` or `SIGTERM` (including S7). `1` for a startup failure (for example `bind`, `epoll_create`) or a fatal runtime error, or if shutdown itself fails. `2` for invalid usage or configuration (G1–G3).

## Tier 0 checks

Formal model checking is deferred. Until then, the broker uses two cheap checks.

**Invariants.** `broker_check_invariants()` runs after every core operation in debug builds. The server also checks the invariants that span layers, at the end of every loop iteration.

| Id | Invariant | Checked in |
|---|---|---|
| I1 | `broker_len <= max_queue_messages` | core |
| I2 | `broker_bytes <= max_queue_bytes` | core |
| I3 | `broker_bytes` equals the sum of the payload lengths of the queued messages | core |
| I4 | If the waiter list is non-empty, the queue is empty | core |
| I5 | The waiter list has no duplicates | core |
| I6 | The number of `CONN_WAITING` connections equals the number of waiters | server |
| I7 | The reserved-bytes counter equals the sum of the reservations held by connections, and does not exceed `max_inflight_bytes` | server |

Ownership (Q3) is checked by ASan, UBSan, and leak checks in the tests, not by assertions.

**Legal transitions.** All state changes go through one function. In debug builds it asserts that the change is one of `OPEN → WAITING`, `WAITING → OPEN`, `OPEN → CLOSING`, `WAITING → CLOSING` (EOF, shutdown), or `→ CLOSED` from any state except `CLOSED`. Anything else is a bug.

## Test scenarios

Integration scenarios are scripted in Python (see [Testing](testing.md)). Unit scenarios use the broker core and parser directly.

**Unit (broker core)**

- Push to `max_queue_messages`, then one more push returns `BROKER_FULL` (Q2).
- Pushes that would pass `max_queue_bytes` return `BROKER_FULL`, and nothing is queued (Q5).
- `broker_pop` on an empty queue returns `NULL`. `broker_bytes` goes back to 0 after the queue is drained.
- Interleaved pushes and pops keep FIFO order (Q1).
- Three consumers wait in order A, B, C. Three pushes hand off to A, B, C (B3).
- A push with a waiter returns `BROKER_HANDOFF` and the queue stays empty (B4, B5).
- `broker_cancel_wait` removes a waiter, and the next push skips it (B7).
- `broker_free` with queued messages leaks nothing under ASan.

**Unit (parser and connection)**

- A header or body split at every byte boundary parses the same as one piece (C5).
- A declared length over `max_message_size` is rejected before any allocation (M1).
- A reservation over `max_inflight_bytes` is rejected (M2).
- An injected allocation failure replies `ERR out of memory`, releases the reservation, and leaves the counter at zero (M3, M4).
- Reservation counter is zero after every path: completed, `FULL`, malformed, disconnect mid-body (M4).

**Integration (server)**

- `PUSH` then `POP` in one connection returns the same bytes.
- Payloads containing `\r\n` and `\0` round-trip unchanged.
- A command split into 1-byte writes works (C5).
- 100 pipelined commands in one write get replies in order (C5, C6).
- Push in one connection, disconnect, pop in a new one. The message is still there (Q2).
- An oversized payload gets `ERR`, and the connection is closed. The server keeps serving others (E1).
- An unknown command gets `ERR unknown command`, and the connection stays usable (E2).
- A client disconnects in the middle of a body: no leak, no crash (E3).
- `PUSH` past the count or byte limit gets `FULL`, and a `POP` makes room again (Q5).
- Enough slow, incomplete `PUSH` requests to pass `max_inflight_bytes`: the next one gets `ERR server busy`, the others complete normally, and the counter returns to zero (M2, M4).
- 1,000 concurrent clients each do `PUSH` + `POP` against one server (use `-m` above the count).
- Waiters A, B, C get messages in FIFO order (B3).
- `BPOP` on an empty queue, then a `PUSH` from another client: the waiter gets the message and the queue stays empty (B4).
- `POP` while another client waits in `BPOP` returns `EMPTY` (B5).
- Client A `BPOP`s and closes. After a short delay, so the server has processed the close, client B pushes. A later `POP` returns the message (C8, B7). Without the delay the outcome depends on event order, which is the Q4 case.
- A client sends `BPOP` and then `PUSH 1\r\nx\r\n` in one write. The `PUSH` is handled only after the `BPOP` is served (C6, B8).
- Half-close, normal case: a client sends `PUSH`, `POP`, then `shutdown(SHUT_WR)`. It gets both replies, then EOF (C7).
- Half-close, incomplete command: a client sends half a `PUSH` body and half-closes. Nothing is queued, and the connection closes (C7, E3).
- Half-close, `BPOP` served at once: with a message queued, `BPOP` followed by `shutdown(SHUT_WR)` gets the message, then EOF (B1, C7).
- Half-close, `BPOP` on an empty queue: the connection closes without parking, and a later push is queued, not lost (C7, C8).
- A consumer pipelines thousands of `POP`s and never reads. It is disconnected once `out` passes `out_limit`. Other clients are unaffected (W2).
- One client pushes as fast as it can while another sends a single `POP`. The `POP` is answered promptly (C4).
- An idle server shows about 0% CPU (C3).
- `ulimit -n 64`, then open 100 connections. The server survives and does not spin (A3).
- Connection number `max_connections + 1` gets `ERR too many connections`, and existing connections still work (A2).
- Startup with an invalid option, a violated relation, or `-m` above the fd limit exits with status 2 and a message (G1–G3, S10).
- `SIGTERM` with an idle connection, a waiting connection, and queued messages: the idle connection sees EOF, the waiter gets `ERR shutting down` then EOF, the listener is gone at once, and the process exits with status 0 and no leaks (S2–S5, S9, S10).
- `SIGTERM` while a client holds unread output: the process exits within `shutdown_timeout_ms` plus a small margin with status 0 (S6, S7).
- A second `SIGTERM` during the grace period makes the process exit at once (S8).

## What to look at while building

- `strace -f -e trace=epoll_wait,read,write,accept4 ./mq-server` shows the rhythm: one `epoll_wait`, then a burst of non-blocking calls.
- `strace -c` under load: syscalls per message.
- `ss -tlnp` and `ss -tan`: the listening socket, backlog, and `TIME_WAIT`.
- Restart the server without `SO_REUSEADDR` and observe `EADDRINUSE`.
- Remove the "only `EPOLLOUT` when needed" rule and watch CPU go to 100%.
- Compare `/proc/<pid>/status` (RSS, threads) with 1,000 idle connections.
- Watch a half-closed socket in `ss -tan`: the broker side is `CLOSE-WAIT`, and the client side is `FIN-WAIT-2`.

## Open questions

1. **Defaults.** `max_queue_bytes` (64 MiB), `max_inflight_bytes` (16 MiB), `out_limit` (8 MiB), and `shutdown_timeout_ms` (2000) are starting points to validate against use cases and tests.
2. **At the in-flight limit.** M2 replies `ERR server busy` and closes. The alternative is to pause reading that connection until bytes are released, or to discard the body and reply `FULL`-style. Rejecting is simpler. Revisit with real use.
3. **Slow and idle clients.** An incomplete `PUSH` holds its reservation for as long as the client stays connected. Idle and slow-client timeouts are needed to bound that, and are on the [Roadmap](../ROADMAP.md).
4. **Half-closed waiters.** C8 cancels the wait on EOF. Supporting a half-closed `BPOP` needs an explicit cancel or a timeout in the protocol first.
