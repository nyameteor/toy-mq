# Testing

Tests are part of the design process, not an afterthought. They describe **observable behavior** and cite the rules in the [Spec](spec.md) (`Q1`, `B3`, ...). When a test and the spec disagree, find out which one states the intended contract before changing either.

## Layers

| Layer | What it tests | Written in | Run with |
|---|---|---|---|
| Unit | Broker core, buffer, parser: ordering, limits, waiter list, invariants. No sockets. | C, with a tiny `ASSERT` macro | `make test` |
| Protocol | Framing, command validation, replies, malformed input. Mostly through the parser directly, plus a few over a socket. | C (parser) and Python (socket) | `make test` |
| Integration | A real `mq-server` process and real TCP clients. | Python `socket` and pytest | `make itest` |
| Failure | Disconnects at each connection state, partial I/O, oversized input, `out_limit`, `EMFILE`, shutdown under load. | Python | `make itest` |

Integration tests do not depend on the behavior of a particular `nc` or `socat`. They talk to the server with raw sockets so that split writes, pipelining, half-close, and abrupt resets are exactly what the test says. `nc` stays a tool for manual exploration.

## Build modes

| Mode | Flags | Used for |
|---|---|---|
| Debug | `-O0 -g -fsanitize=address,undefined`, assertions on (`broker_check_invariants`, transition checks) | Default for tests. |
| Release | `-O2`, `-DNDEBUG` | Smoke tests and later benchmarks. |

Warnings are on everywhere (`-Wall -Wextra -Wpedantic -Wshadow -Wconversion`) and treated as errors in CI-style runs. Tests must be clean under ASan and UBSan, and `valgrind --leak-check=full` is run on the server periodically.

## Python tooling

The integration tests live in `tests/integration/` with their own `pyproject.toml`, managed with [uv](https://docs.astral.sh/uv/).

```sh
make itest                                         # run the tests (builds the server first)
make check-py                                      # ruff check, ruff format --check, ty check

# the same, by hand
MQ_SERVER=$PWD/build/debug/mq-server uv run --project tests/integration pytest tests/integration
uv run --project tests/integration ruff check      # lint
uv run --project tests/integration ruff format --check
uv run --project tests/integration ty check        # type check
```

Conventions:

- A pytest fixture starts `mq-server` on a free port, waits until it accepts connections, and stops it after the test. The server binary path comes from `MQ_SERVER` (the Makefile sets it) or defaults to `build/debug/mq-server`.
- Every socket operation has a timeout. A hung server fails the test instead of hanging the run. Use a per-test timeout too (`pytest-timeout`).
- A small client helper (send bytes, read exactly `n` bytes, read a reply line) keeps the tests short and readable.
- Tests that need stress (many clients, many messages) are marked `stress`, and tests that signal the server are marked `signals`, so either can be deselected (`-m "not stress"`).
- Signal tests (shutdown, rules S1–S10) skip themselves when the environment does not let the test process signal its child, as some sandboxes do. A run that skips them has **not** verified shutdown. Check the skip count in the pytest summary.
- LeakSanitizer needs `ptrace`. Where it is not available, run with `ASAN_OPTIONS=detect_leaks=0`. The server then still checks its own allocation counter at exit (it prints `BUG: N allocation(s) not freed at exit`), and the fixture fails the test if that line appears.
- After each test, the fixture checks that the server is still alive and exited cleanly where the test expects it to.

## Making the tests mean something

- The [scenario list in the Spec](spec.md#test-scenarios) is the checklist. Each scenario becomes at least one test, named after the rule it checks.
- Feed the parser one byte at a time in unit tests too. Most framing bugs show up there.
- Disconnect at each connection state: after a partial header, in the middle of a body, while waiting in `BPOP`, with output pending, while closing. Do it both as a full `close()` and as `shutdown(SHUT_WR)` (half-close), because the server must treat them differently only for a waiting connection.
- Check resource accounting after every failure test: the in-progress reserved-bytes counter returns to zero and the queue's byte count matches its contents. The server's debug invariants (I3, I7) catch drift, and tests should make sure a debug build is what runs.
- For allocation failure, inject a failing allocation in the unit tests (a small wrapper used by the parser), since it is hard to trigger from outside.
- Tests that depend on the server having processed a close (a disconnected waiter) must wait for it, with a short delay or a retry loop, and say so in a comment. Otherwise they test event ordering, not the rule.
- For a new rule, write the failing test first when practical, and see it fail for the right reason.
- Treat a flaky test as a bug in the test or in the server. Do not retry it away.

## Later

- Fuzz the parser with libFuzzer or AFL++. It takes bytes and no I/O, so it is a natural target.
- Run a short `valgrind` and sanitizer soak in a script.
- Trace checking against a formal model, if one is built (see the [Roadmap](../ROADMAP.md)).
