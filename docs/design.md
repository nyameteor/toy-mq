# Design

What `toy-mq` is, the contract it promises, and the reasons behind its main choices. Detailed behavior is in the [Spec](spec.md). The wire format is in the [Protocol](protocol.md).

## What toy-mq is

A single-node, in-memory **message broker** written in C for Linux. Producers push messages into a queue over TCP. Consumers pop them. The broker sits in the middle and owns the queue.

```text
Producer ──TCP──▶ ┌────────────── broker ──────────────┐ ──TCP──▶ Consumer
Producer ──TCP──▶ │  connections → parser → queue core │ ──TCP──▶ Consumer
                  └────────────────────────────────────┘
```

It is a learning project and also a small system in its own right. It is built as one continuously evolving implementation, not as a series of versions.

## Engineering Quality

Although toy-mq is a personal project with a learning-oriented
origin, it is not intended to be a disposable prototype.

The project aims to follow production-quality engineering
practices while keeping its scope small and focused.

Priorities include:

- Correct and well-defined behavior.
- Robust resource and memory management.
- Reliable connection and error handling.
- Clear module boundaries and ownership.
- Comprehensive automated testing.
- Maintainable and well-documented code.
- Predictable operational behavior.

Production readiness should be evaluated against explicitly
defined requirements, supported use cases, and deployment
constraints rather than assumed from feature completeness.

The project should avoid unnecessary complexity and should
not introduce features solely to appear production-ready.

## Goals

- Learn Linux systems programming in C: sockets, file descriptors, non-blocking I/O, `epoll`, signals, and memory ownership.
- Make the "event loop drives a state machine" relationship concrete.
- Have correct, well-defined behavior, with limits and failure paths specified and tested.
- Keep the architecture small and understandable. Correctness comes before optimization.

## Non-goals

- Persistence, clustering, replication, consensus.
- Compatibility with any real protocol (AMQP, MQTT, Kafka).
- Platforms other than Linux.
- Features added only to look production-ready. Production readiness is judged against explicit requirements, not assumed.

Authentication, TLS, and other topics are tracked in the [Roadmap](../ROADMAP.md) when they become relevant.

## Semantics

The contract that the implementation and tests must agree on. Most of the interesting bugs live here, not in the syscalls.

| Question | Answer |
|---|---|
| Pattern | Point-to-point work queue. Each message goes to at most one consumer (competing consumers). |
| Queues | One queue. |
| Ordering | FIFO **dispatch** order. With several consumers, processing order is not guaranteed. |
| Delivery | **At-most-once.** |
| Durability | None. A restart loses everything. |
| Limits | Header line, message size, queue length, queued bytes, in-progress request bytes, connections, per-connection buffers. See [Protocol](protocol.md#limits) and [Spec](spec.md#configuration-and-resource-limits-g). |
| Client EOF | End of that client's input. Completed commands are answered. A pending `BPOP` is cancelled, because EOF cannot be told apart from a full close. |

**Why at-most-once.** A successful `write()` only means the bytes reached the kernel's send buffer. It does not mean the consumer got them. If the consumer disconnects at that moment, the message is gone. "No message is ever lost" needs an application-level acknowledgement, which is on the [Roadmap](../ROADMAP.md).

**Why not exactly-once.** It cannot be guaranteed across a network without the consumer's cooperation (idempotency or deduplication). Out of scope on purpose.

## Architecture

Three layers. Only the outer one touches the OS.

```text
┌──────────────────────────────────────────────────────────┐
│ Server                                                   │  epoll loop, accept, read/write,
│                                                          │  signals, startup and shutdown
├──────────────────────────────────────────────────────────┤
│ Connection and protocol                                  │  per-connection buffers,
│   bytes → frames → commands, replies → bytes             │  framing, parsing, state machine
├──────────────────────────────────────────────────────────┤
│ Broker core (no I/O, no syscalls)                        │  queue, waiting consumers,
│   push / pop / pop_or_wait / cancel_wait                 │  limits, invariants
└──────────────────────────────────────────────────────────┘
```

**The broker core does no I/O.** It takes an operation and returns what should happen ("queued", "hand this message to that waiter"). This is sometimes called a *sans-I/O* design. It pays off three ways:

- The core is unit-testable without sockets.
- It maps almost one-to-one onto a future formal model.
- Its state and invariants stay small enough to understand completely.

No further abstraction is introduced until a concrete need appears. In particular, there is no pluggable runtime or transport.

## Decisions made

| Decision | Choice | Reason | Alternatives, if ever revisited |
|---|---|---|---|
| Concurrency | One thread, one `epoll` loop, level-triggered | Simplest model that serves many clients and makes `BPOP` natural: a waiting connection is just a state. Level-triggered cannot stall a connection by forgetting to drain it. | Edge-triggered, thread per connection, one loop per thread, `io_uring`. |
| Wire format | Text header, length-prefixed binary-safe body | Testable with `nc`, binary-safe. Same idea as beanstalkd and Redis RESP. | Binary framing. |
| Full queue | Reject with `FULL` | Simple, explicit. The producer decides. | Block the producer by not reading its socket. |
| Empty queue | `POP` replies `EMPTY`, `BPOP` parks the connection | Both styles of consumer are supported. Waiters are served FIFO. | `BPOP <ms>` with a timeout. |
| Delivery | At-most-once | Simplest. Loss on disconnect is a documented property. | At-least-once with `ACK`. |
| Slow consumer | Limit `out` and disconnect | Bounded memory, like Redis's `client-output-buffer-limit`. | Prefetch windows (with acks). |
| Memory limits | Separate limits for queued messages, queued bytes, message size, and in-progress `PUSH` bytes. No global budget. | Each limit protects a different thing. Queue limits alone do not bound total memory, so connection buffers have their own limits. | A global memory budget. |
| `PUSH` body allocation | Allocate the full payload once the header is validated and its bytes are reserved | Simple, with no repeated `realloc`. The reservation bounds what slow clients can hold. | Allocate as bytes arrive. |
| Shutdown | Close the listener, answer waiters with `ERR shutting down`, flush output until a deadline, discard queued messages, exit 0 | Orderly and bounded in time. It is not a drain: the broker has no persistence. | A drain mode. |
| Message memory | One allocation per message, copied into the consumer's `out` at handoff | Simple ownership: one owner at a time. | Slab or ring buffer, reference counting for fan-out. |
| Signals | `signalfd` in the `epoll` set | No handler and no race between a flag check and sleeping. | Self-pipe, `epoll_pwait` with a flag. |

Write down the owner of every buffer at every step. That is the C lesson, and it is what Rust would later turn into compile-time checks.

## Linux details the server must handle

Each is covered by a rule in the [Spec](spec.md).

- **Partial `read`/`write`.** Always buffer. A `write` of N bytes can return less than N.
- **`EINTR`.** A signal interrupted a call. Retry.
- **`EAGAIN`/`EWOULDBLOCK`.** Nothing to read, or no room to write. Wait for readiness.
- **Peer closed.** `read` returns 0. `ECONNRESET` means the peer reset the connection.
- **`SIGPIPE`.** Writing to a closed socket kills the process by default. Ignore it, and use `MSG_NOSIGNAL`.
- **`SO_REUSEADDR`.** Without it, restarting fails with `EADDRINUSE` while old connections are in `TIME_WAIT`.
- **`TCP_NODELAY`.** Nagle plus delayed ACKs can add about 40 ms to small request/response exchanges.
- **fd limits.** `accept` fails with `EMFILE` at `ulimit -n`. Under level-triggered polling this can become a busy loop.
- **`accept4(..., SOCK_NONBLOCK | SOCK_CLOEXEC)`.** Sets both flags atomically.

## Deferred

Not part of the current design, and kept out on purpose:

- **Formal model checking.** For now the core uses explicit state enums and debug-build invariants ([Spec: Tier 0 checks](spec.md#tier-0-checks)).
- **Benchmarks and performance experiments.**
- **A Rust implementation.**

See the [Roadmap](../ROADMAP.md).
