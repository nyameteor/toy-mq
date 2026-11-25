# TODO

Concrete tasks for the current milestone: **the first working broker**, as described in the [Spec](docs/spec.md). Larger ideas are in the [Roadmap](ROADMAP.md).

Each step is one reviewable change: spec first where something is unclear, then tests, then code.

## Docs

- [ ] Review the docs ([Design](docs/design.md), [Spec](docs/spec.md), [Protocol](docs/protocol.md), [Testing](docs/testing.md)).
- [ ] Validate the default limits listed in the [Spec's open questions](docs/spec.md#open-questions) once there are tests to run against.
- [ ] Add `STATS` to the protocol and spec when it is scheduled.

## M0: Project setup

- [ ] `Makefile` with debug and release modes, warning flags, sanitizers, and `make test`.
- [ ] `tests/unit/` skeleton with the `ASSERT` macro.
- [ ] `tests/integration/` with `pyproject.toml` (pytest, pytest-timeout, ruff, ty), server fixture, and client helper.
- [ ] `.clang-format` (and decide on `clang-tidy`).

## M1: Broker core

- [ ] `msg_t`, FIFO queue bounded by messages and payload bytes, `broker_push`, `broker_pop`, `broker_len`, `broker_bytes` (Q1–Q3, Q5).
- [ ] Waiter list: `broker_pop_or_wait`, `broker_cancel_wait`, handoff, FIFO (B1–B5, B7).
- [ ] `broker_check_invariants` (I1–I5).
- [ ] Unit tests for the core scenarios in the Spec.

## M2: Server skeleton, `PUSH`/`POP`/`QUIT`

- [ ] Option parsing and startup checks: G1–G3, exit status 2.
- [ ] Growable `buf_t`, with unit tests.
- [ ] Parser: header and body framing, `max_message_size` check before allocation, byte-at-a-time test (C5, E1–E3, M1).
- [ ] Reserve and release functions for in-progress bytes, with the counter (M2–M5, I7), and an allocation-failure hook for tests.
- [ ] `epoll` loop, non-blocking listen and accept, per-connection state (C1–C4, A1).
- [ ] Reading and optimistic writing, `EPOLLOUT` only when needed (W1, W3).
- [ ] `PUSH`, `POP`, `QUIT`, `FULL`, `ERR unknown command`.
- [ ] Python integration tests for basic flows, split writes, pipelining, and limits.

## M3: `BPOP` and EOF handling

- [ ] `CONN_WAITING`, handoff into a connection's `out`, pending list (B2–B6).
- [ ] EOF handling: `CONN_OPEN` flushes then closes (C7), `CONN_WAITING` cancels the wait (C8), errors close at once (C9).
- [ ] Input buffering while waiting (B8).
- [ ] State-transition assertion and invariant I6.
- [ ] Integration tests: FIFO waiters, closed waiter, half-close cases, `BPOP` then `PUSH` in one write.

## M4: Limits and failure paths

- [ ] `out_limit` disconnect (W2).
- [ ] `max_connections` and `ERR too many connections` (A2).
- [ ] `EMFILE` reserve-fd handling (A3).
- [ ] `max_inflight_bytes` rejection and `ERR server busy` (M2).
- [ ] Failure tests: disconnect at every connection state, slow consumer, `ulimit -n`, many slow incomplete pushes.

## M5: Shutdown and hardening

- [ ] `signalfd`, listener closed first, waiters answered with `ERR shutting down`, queued messages discarded and counted (S1–S5).
- [ ] Flush deadline with `shutdown_timeout_ms`, second-signal handling (S6–S8).
- [ ] Exit statuses 0, 1, and 2 (S10), clean exit with no leaks (S9).
- [ ] Full suite clean under ASan and UBSan. Valgrind run.
- [ ] Review pass over fd and memory ownership on every error path.

## Next

- [ ] `STATS` command (see the [Roadmap](ROADMAP.md)).
