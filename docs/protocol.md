# Protocol

The wire protocol between clients and the broker. It is the starting point for the broker's behavior and is refined as the [Spec](spec.md) and the tests expose problems.

## Framing

- TCP, one byte stream per connection.
- Every command and reply starts with a **header line**: ASCII, space-separated, ending in `\r\n`.
- A payload, when present, follows the header. Its length is given in the header. It ends with an extra `\r\n` so it stays readable in `nc`.
- Payloads are arbitrary bytes, including `\r\n` and `\0`.

```text
PUSH 5\r\n
hello\r\n
```

The body is read by length, never by scanning for `\r\n`.

## Limits

| Limit | Default | When exceeded |
|---|---|---|
| Header line length | 64 bytes | `ERR line too long`, then the connection is closed |
| Payload size | 1 MiB | `ERR message too large`, then the connection is closed |
| Queue length | 1024 messages | `PUSH` gets `FULL` |
| Queued payload bytes | 64 MiB | `PUSH` gets `FULL` |
| Payload bytes of incomplete `PUSH` requests, across all connections | 16 MiB | `ERR server busy`, then the connection is closed |
| Connections | 256 | `ERR too many connections`, then the connection is closed |

Everything except the header line length is configurable. See the [Spec](spec.md#configuration-and-resource-limits-g).

After a framing error the server cannot tell where the next command begins, so it closes the connection. The same applies to `ERR server busy`, because the `PUSH` body that follows cannot be skipped safely.

`FULL` means "the queue cannot take this message now". The client may retry later. A message larger than the payload limit is never accepted.

## Commands

| Command | Reply | Notes |
|---|---|---|
| `PUSH <n>\r\n<n bytes>\r\n` | `OK` or `FULL` | Appends to the tail. If a consumer is waiting, the message goes straight to it. |
| `POP\r\n` | `MSG <n>\r\n<n bytes>\r\n` or `EMPTY` | Never blocks. |
| `BPOP\r\n` | `MSG <n>\r\n<n bytes>\r\n` | Blocks until a message is available. Waiting consumers are served FIFO. |
| `QUIT\r\n` | `OK`, then the server closes | |

Errors are `ERR <text>\r\n`. An unknown command gets `ERR unknown command` and the connection stays open, because the header line was still framed correctly. Other errors close the connection after the reply: `ERR line too long`, `ERR bad length` (the `PUSH` length is missing, has extra arguments, or is not made of decimal digits only), `ERR message too large`, `ERR bad payload terminator` (the body is not followed by `\r\n` or `\n`), `ERR server busy`, `ERR out of memory`, `ERR too many connections`. A known command with the wrong arguments (for example `POP 1`) gets `ERR bad arguments` and the connection stays open. During server shutdown a waiting `BPOP` is answered with `ERR shutting down`.

Commands on one connection are handled in order. A client may send several commands without waiting for replies (pipelining). Replies come back in the same order. While a connection is waiting in `BPOP`, the commands it sent after the `BPOP` are held and handled after the `BPOP` is answered.

### Closing a connection

- A client may send its commands and then `shutdown(SHUT_WR)`. The server answers every complete command it received, then closes. An incomplete command is discarded.
- A client waiting in `BPOP` must keep its sending side open. If the server sees EOF from a waiting client, it cancels the wait and closes, because it cannot tell a half-close from a full close. A `BPOP` that is answered at once (a message is queued) is unaffected.

### Not yet

Planned, not part of the current protocol. See the [Roadmap](../ROADMAP.md).

| Command | Reply | Notes |
|---|---|---|
| `STATS\r\n` | `STATS <key>=<value> ...` | Queue length, connections, totals. For debugging. |
| `BPOP <ms>\r\n` | `MSG ...` or `EMPTY` | Gives up after `<ms>` milliseconds. |
| `ACK <id>\r\n` | `OK` or `ERR unknown id` | With acks, deliveries would look like `MSG <id> <n>\r\n...`. |

## Example session

```text
$ nc -C localhost 7878
PUSH 5
hello
OK
POP
MSG 5
hello
POP
EMPTY
QUIT
OK
```

`nc` sends `\n`, not `\r\n`, unless run with `-C`. Use `nc -C`, or rely on the server accepting a bare `\n` at the end of header lines and payloads. The server accepts both. Replies always use `\r\n`.
