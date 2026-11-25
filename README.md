# toy-mq

A small, in-memory message broker in C for Linux. It is a learning project for **systems programming, event-driven I/O, and message-broker design**, and it is built with production-quality engineering practices within a deliberately small scope.

One project, one implementation that evolves over time. Direction and open items live in the [Roadmap](ROADMAP.md) and the [TODO](TODO.md).

**Status:** the first working broker is implemented (`PUSH`, `POP`, `BPOP`, `QUIT`, limits, graceful shutdown) and is under review. The [Spec](docs/spec.md) is the reference for its behavior.

## What it is

- A standalone broker process. TCP, a single-threaded `epoll` event loop, one in-memory FIFO queue.
- Commands: `PUSH`, `POP`, `BPOP`, `QUIT`.
- Point-to-point work queue with at-most-once delivery.
- Many concurrent connections, each with an explicit state machine, with limits on sizes, connections, and buffers.

## Docs

| Doc | Content |
|---|---|
| [Design](docs/design.md) | Goals, semantics, architecture, and the decisions made. |
| [Spec](docs/spec.md) | Behavior rules, interfaces, state machine, test scenarios. The primary reference. |
| [Protocol](docs/protocol.md) | The wire format. |
| [Testing](docs/testing.md) | Test layers, tooling, and conventions. |
| [Roadmap](ROADMAP.md) | Larger capabilities and open directions. |
| [TODO](TODO.md) | Concrete tasks for current development. |
| [References](docs/references.md) | Books, source code, and tools. |
| [AGENTS.md](AGENTS.md) | How the AI agent works on this project. |

## Layout

```text
docs/              design, spec, protocol, testing, references
src/               C sources: broker core, parser, connection, server
tests/unit/        C unit tests
tests/integration/ Python integration tests (uv, pytest, ruff, ty)
Makefile           build (debug and release) and test targets
```

## Quick try

```sh
make                              # debug build: build/debug/mq-server
build/debug/mq-server -p 7878     # or: make MODE=release, build/release/mq-server
make test                         # unit tests and integration tests
make check-py                     # ruff and ty on the Python tests
```

```text
$ nc -C localhost 7878
PUSH 5
hello
OK
POP
MSG 5
hello
```
