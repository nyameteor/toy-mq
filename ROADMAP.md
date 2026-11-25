# Roadmap

Larger capabilities, milestones, and open directions. Items here are possibilities, not commitments. The roadmap changes as the project does. Concrete current work is in the [TODO](TODO.md).

## Next, after the first broker is done

- **`STATS` command.** Queue length and bytes, connections, in-progress request bytes, totals. For debugging and later benchmarks.
- **`BPOP <ms>` and explicit cancel.** A timeout for waiting consumers, which also gives half-closed clients a defined way to wait (see rule C8 in the [Spec](docs/spec.md)). Needs timers (`timerfd`, or the `epoll_wait` timeout). Decide the reply for a timeout.
- **Idle and slow-client timeouts.** An incomplete `PUSH` currently holds its reserved bytes for as long as the client stays connected.
- **Parser fuzzing.** libFuzzer or AFL++ against the parser.
- **Production-readiness criteria.** Write down the supported use cases, deployment constraints, and operational requirements, then evaluate the broker against them. Probably includes logging, configuration, resource limits, and observability.
- **Global memory budget.** One limit that covers queued bytes, in-progress requests, and all connection buffers, if the per-area limits turn out to be too hard to reason about.
- **Lazy body allocation.** Allocate `PUSH` bodies as bytes arrive instead of up front, if the reservation approach proves too coarse.

## Later directions

- **Acknowledgements and redelivery.** At-least-once delivery with `ACK <id>`. Duplicates and requeue ordering become real questions. Worth modeling before implementing.
- **Formal model checking.** A small Stateright or TLA+ model of connect, disconnect, push, pop, `BPOP` handoff, and waiters. The key abstraction is one `in_transit` FIFO per client, covering everything between the broker's decision and the client's application, because without it the model cannot express message loss on disconnect. Properties to check: queue within limits, a waiter implies an empty queue, every waiter is connected, no message dispatched twice, FIFO dispatch, and "no loss" (which is expected to fail under at-most-once). Then acks, then trace checking against a log from the C server. The debug-build invariants in the [Spec](docs/spec.md#tier-0-checks) are the same properties.
- **Named queues.**
- **Pub/sub fan-out.** Needs reference-counted messages or a copy per subscriber.
- **Benchmarks and performance experiments.** Questions to answer, not numbers to produce: one connection's cost, `TCP_NODELAY`, `writev` batching, edge-triggered `epoll`, and `perf` flame graphs.
- **Other I/O models.** `poll`/`select` backends for comparison, one loop per thread, `io_uring`.
- **Persistence.** An append-only log, with `fsync` policy as the real topic.
- **Authentication and TLS.**
- **A C client library**, and possibly bindings.
- **A Rust implementation** on Mio, for comparison.
