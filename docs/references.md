# References

Grouped by what they help with. Items marked ★ are the closest to this project.

## Books

**Linux and sockets**

- ★ *The Linux Programming Interface*, Michael Kerrisk. The reference for Linux system calls. Chapters 56–61 (sockets) and 63 (alternative I/O models: `select`, `poll`, `epoll`, signal-driven I/O) cover most of this project.
- *UNIX Network Programming, Vol. 1*, W. Richard Stevens. The classic on sockets, TCP edge cases, and server designs.
- *Advanced Programming in the UNIX Environment*, Stevens & Rago. Processes, signals, file I/O.
- ★ *Computer Systems: A Programmer's Perspective* (CS:APP), Bryant & O'Hallaron. Chapters 10–12 build a tiny server and then make it concurrent three ways: processes, I/O multiplexing, threads. It follows a similar progression to the one this project takes, with a different protocol.
- [Beej's Guide to Network Programming](https://beej.us/guide/bgnet/). Free, short, practical. A good first read before writing the server.

**C**

- *Modern C*, Jens Gustedt. Free online. C17, written for people who already program.
- *Effective C*, Robert Seacord. Undefined behavior, integer pitfalls, safe idioms.

**Performance**

- *Systems Performance*, Brendan Gregg. Methodology, `perf`, flame graphs, and how not to fool yourself.

**Messaging semantics**

- *Designing Data-Intensive Applications*, Martin Kleppmann. Chapter 11 (stream processing) covers brokers, acks, redelivery, and ordering.

**Formal methods**

- *Practical TLA+*, Hillel Wayne, and the free site [learntla.com](https://learntla.com).
- *Specifying Systems*, Leslie Lamport. Free PDF. Deeper reading.

## Build-your-own guides

- ★ [Build Your Own Redis with C/C++](https://build-your-own.org/redis/), James Smith. Free online. It covers sockets, a length-prefixed protocol, `poll`, an event loop, timers, and data structures, in roughly the order this project needs them.
- [CodeCrafters](https://codecrafters.io): "Build your own Redis" and "Build your own Kafka" challenges, with automated tests.

## Blogs and articles

- ★ [Concurrent Servers](https://eli.thegreenplace.net/2017/concurrent-servers-part-1-introduction/), Eli Bendersky. A series that goes from a sequential server to threads, then `select`, then `epoll`, then libuv, and ends with a Redis case study. It covers the same ground this project does, and then some.
- [The C10K problem](http://www.kegel.com/c10k.html), Dan Kegel. Old, but it explains why event loops exist.
- [Epoll is fundamentally broken, parts 1 and 2](https://idea.popcount.org/2017-02-20-epoll-is-fundamentally-broken-12/), Marek Majkowski. `epoll` tracks file *descriptions*, not fds, plus multi-threaded `accept` pitfalls. Read before writing the event loop.
- [How NOT to Measure Latency](https://www.youtube.com/watch?v=lJ8ydIuPFeU), Gil Tene (talk). Coordinated omission and percentiles. Watch before benchmarking.
- [Lord of the io_uring](https://unixism.net/loti/). For the `io_uring` stretch goal.
- [Julia Evans' zines](https://wizardzines.com), especially the ones on strace, networking, and Linux debugging tools.
- [Brendan Gregg's site](https://www.brendangregg.com): flame graphs, `perf` examples, bpftrace one-liners.

## Source code to read

Small and directly relevant:

- ★ [beanstalkd](https://github.com/beanstalkd/beanstalkd). A small work-queue server in C with a single-threaded `epoll` loop and a text protocol with length-prefixed bodies (`put <bytes>`, `reserve`, `delete`). It is the closest real-world relative of `toy-mq`. Start with `prot.c`: its per-connection states (waiting for a command, waiting for data, sending a job, waiting, closing) map onto the connection state machine in the [Spec](spec.md#connection-state-machine), and it handles waiting consumers and disconnects.
- ★ [Redis](https://github.com/redis/redis): `src/ae.c` (event loop, about 500 lines), `ae_epoll.c` and `ae_select.c` (pluggable backends), `anet.c` (socket helpers), and `networking.c` (client buffers, output limits). Single-threaded C.
- [NATS server protocol](https://docs.nats.io/reference/reference-protocols/nats-protocol). A good example of a simple text protocol with `PUB <subject> <bytes>`. The server is in Go.

Event-loop libraries:

- [libev](http://software.schmorp.de/pkg/libev.html), [libevent](https://github.com/libevent/libevent), [libuv](https://github.com/libuv/libuv). Read libuv's design overview for the readiness vs completion distinction.

Messaging libraries. These are **brokerless**, a different architecture from `toy-mq`, so read them for messaging patterns and API design:

- [ZeroMQ / libzmq](https://github.com/zeromq/libzmq), and especially the [ZeroMQ Guide](https://zguide.zeromq.org), which is excellent on messaging patterns and reliability.
- [NNG](https://github.com/nanomsg/nng). Smaller C codebase with an async I/O core.
- [NanoMQ](https://github.com/nanomq/nanomq). An MQTT broker built on NNG. Large, so browse it selectively.

Rust (for later):

- [Mio](https://github.com/tokio-rs/mio). A thin layer over `epoll`. The right level for the first Rust version.
- [Tokio](https://github.com/tokio-rs/tokio). See what a full runtime adds, after building with Mio.
- [Stateright](https://github.com/stateright/stateright) and its [book](https://www.stateright.rs). It includes actor-model examples (such as a register and Paxos) that resemble a broker.

Testing philosophy:

- [TigerBeetle](https://github.com/tigerbeetle/tigerbeetle) and FoundationDB's simulation testing. Deterministic simulation is the testing counterpart of model checking. Worth reading about once the event loop exists.

## Tools

**Build and code quality**

- `gcc`/`clang` with `-std=c17 -D_GNU_SOURCE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -g`.
- Sanitizers in debug builds: `-fsanitize=address,undefined`.
- A plain `Makefile`. Small enough to understand fully, and it is part of the learning.
- `bear -- make` generates `compile_commands.json` for `clangd`.
- `clang-format`, `clang-tidy`, `cppcheck`.

**Debugging**

- `gdb`, and [`rr`](https://rr-project.org) for record-and-replay debugging, which is invaluable for event-loop bugs.
- `valgrind --leak-check=full` (memcheck), and `valgrind --tool=massif` for heap profiles.
- `strace -f -tt`, `ltrace`.

**Network**

- `nc -C` (sends `\r\n`), `socat`, `ss -tanp`, `tcpdump -i lo port 7878`, Wireshark.

**Performance**

- `perf stat`, `perf record` + [FlameGraph](https://github.com/brendangregg/FlameGraph), `bpftrace`.
- `taskset` / `numactl` for pinning, `hyperfine` for command-level timing.
- [HdrHistogram_c](https://github.com/HdrHistogram/HdrHistogram_c) for latency percentiles in the load generator.

**Testing**

- Unit tests: a tiny homemade `ASSERT` macro is enough, or a single-header library such as [greatest](https://github.com/silentbicycle/greatest) or [µnit](https://nemequ.github.io/munit/).
- Integration tests: Python `socket` with [pytest](https://docs.pytest.org) is the quickest way to script edge cases like split writes, pipelining, and abrupt disconnects. Tooling: [uv](https://docs.astral.sh/uv/) (environments and running), [ruff](https://docs.astral.sh/ruff/) (lint and format), and [ty](https://docs.astral.sh/ty/) (type checking). See [Testing](testing.md).
- Fuzzing: the protocol parser is a natural fuzz target. Use libFuzzer (`clang -fsanitize=fuzzer,address`) or AFL++.
