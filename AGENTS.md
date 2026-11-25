# AGENTS.md

Guidance for AI agents working on `toy-mq`. Project background is in the [README](README.md) and [Design](docs/design.md), including the engineering quality goals.

## Project in one paragraph

A small C message broker for Linux: single-threaded `epoll`, one in-memory queue, `PUSH`/`POP`/`BPOP`/`QUIT`, at-most-once delivery. One evolving implementation, not versions. Learning-oriented, with production-quality engineering practices in a small scope.

## Read first

- [Spec](docs/spec.md): the behavior rules (`Q1`, `B3`, ...). The primary reference.
- [Design](docs/design.md), [Protocol](docs/protocol.md), [Testing](docs/testing.md).
- [TODO](TODO.md) for current tasks, [Roadmap](ROADMAP.md) for deferred ideas.

## How to work

- **Spec first, but iterative.** Clarify or update the Spec for the behavior you are changing, then tests, then code. If code and Spec disagree, say so and ask which is right.
- **Small, reviewable changes.** The agent writes most of the code. The user reviews and asks questions. Do not generate the whole broker at once.
- **Explain significant changes:** the purpose, alternatives and trade-offs, what is an agreed decision versus a new suggestion, and uncertainties. Cite the source (beanstalkd, Redis, man pages, papers) when an approach is borrowed, and say what problem it solves.
- **Do not silently decide.** For choices that affect architecture, behavior, or scope, present options with a recommendation and ask. Record agreed decisions in the Spec or Design doc.
- **Keep it simple.** No plugin systems, no speculative abstractions, no features added to look production-ready. Formal model checking is deferred. Use explicit state enums and debug-build invariants.
- **Be a learning partner.** Explain C idioms, APIs, ownership, and error paths when asked, and point to focused reference code.

## Code and review checklist

- Ownership of every allocation and every fd, on every path, including errors.
- Partial `read`/`write`, `EINTR`, `EAGAIN`, and buffer bounds.
- Connection state transitions go through one function.
- Cleanup on every failure path. No leaks under ASan, UBSan, valgrind.
- The broker core does no I/O.

## Tests and tooling

- C unit tests with a tiny `ASSERT` macro (`make test`). Python integration tests with `socket` and `pytest`.
- Python tools: `uv`, `ruff`, `ty` (see [Testing](docs/testing.md)).
- Tests cite Spec rules and describe observable behavior. Do not change a test or the Spec just to make them match without finding the intended contract.
- Run the relevant tests before reporting a change as done.

## Git

Do not commit or push unless explicitly asked.
