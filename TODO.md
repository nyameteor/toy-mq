# TODO

Concrete tasks for the current milestone: **the first working broker**, as described in the [Spec](docs/spec.md). Larger ideas are in the [Roadmap](ROADMAP.md).

Each step is one reviewable change: spec first where something is unclear, then tests, then code.

## Docs

- [ ] Review the docs ([Design](docs/design.md), [Spec](docs/spec.md), [Protocol](docs/protocol.md), [Testing](docs/testing.md)).
- [ ] Validate the default limits listed in the [Spec's open questions](docs/spec.md#open-questions) once there are tests to run against.
- [ ] Add `STATS` to the protocol and spec when it is scheduled.

## M0: Project setup

- [x] `Makefile` with debug and release modes, warning flags, sanitizers, and `make test`.
- [x] `tests/unit/` skeleton with the `ASSERT` macro.
- [x] `tests/integration/` with `pyproject.toml` (pytest, pytest-timeout, ruff, ty), server fixture, and client helper.
- [ ] `.clang-format` (and decide on `clang-tidy`). `clang-format` is installed here but no style is chosen yet.

## M1: Broker core

- [x] `msg_t`, FIFO queue bounded by messages and payload bytes, `broker_push`, `broker_pop`, `broker_len`, `broker_bytes` (Q1–Q3, Q5).
- [x] Waiter list: `broker_pop_or_wait`, `broker_cancel_wait`, handoff, FIFO (B1–B5, B7).
- [x] `broker_check_invariants` (I1–I5).
- [x] Unit tests for the core scenarios in the Spec.

## M2: Server skeleton, `PUSH`/`POP`/`QUIT`

- [x] Option parsing and startup checks: G1–G3, exit status 2.
- [x] Growable `buf_t`, with unit tests.
- [x] Parser: header and body framing, `max_message_size` check before allocation, byte-at-a-time test (C5, E1–E3, M1).
- [x] Reserve and release functions for in-progress bytes, with the counter (M2–M5, I7), and an allocation-failure hook for tests.
- [x] `epoll` loop, non-blocking listen and accept, per-connection state (C1–C4, A1).
- [x] Reading and optimistic writing, `EPOLLOUT` only when needed (W1, W3).
- [x] `PUSH`, `POP`, `QUIT`, `FULL`, `ERR unknown command`.
- [x] Python integration tests for basic flows, split writes, pipelining, and limits.

## M3: `BPOP` and EOF handling

- [x] `CONN_WAITING`, handoff into a connection's `out`, pending list (B2–B6).
- [x] EOF handling: `CONN_OPEN` flushes then closes (C7), `CONN_WAITING` cancels the wait (C8), errors close at once (C9).
- [x] Input buffering while waiting (B8).
- [x] State-transition assertion and invariant I6.
- [x] Integration tests: FIFO waiters, closed waiter, half-close cases, `BPOP` then `PUSH` in one write.

## M4: Limits and failure paths

- [x] `out_limit` disconnect (W2).
- [x] `max_connections` and `ERR too many connections` (A2).
- [x] `EMFILE` reserve-fd handling (A3).
- [x] `max_inflight_bytes` rejection and `ERR server busy` (M2).
- [x] Failure tests: disconnect at every connection state, slow consumer, `ulimit -n`, many slow incomplete pushes.

## M5: Shutdown and hardening

- [x] `signalfd`, listener closed first, waiters answered with `ERR shutting down`, queued messages discarded and counted (S1–S5).
- [x] Flush deadline with `shutdown_timeout_ms`, second-signal handling (S6–S8).
- [x] Exit statuses 0, 1, and 2 (S10), clean exit with no leaks (S9).
- [x] Full suite clean under ASan, UBSan, and LeakSanitizer.
- [ ] Valgrind run (valgrind is not installed on the development machine).
- [ ] Review pass over fd and memory ownership on every error path.

## Next

- [x] `STATS` command (see the [Roadmap](ROADMAP.md)).
