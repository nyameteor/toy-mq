/* Server layer: the epoll loop, sockets, signals, and process lifecycle. */
#ifndef MQ_SERVER_H
#define MQ_SERVER_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char *bind_addr;            /* IPv4 address */
    uint16_t    port;                 /* 0 = pick a free port */
    size_t      max_connections;
    size_t      max_queue_messages;
    size_t      max_queue_bytes;
    size_t      max_message_size;
    size_t      max_inflight_bytes;
    size_t      out_limit;
    size_t      shutdown_timeout_ms;
} config_t;

/* Fixed fds the server holds besides client connections: the listening socket,
 * epoll, signalfd, the spare fd for EMFILE handling, and stdin/stdout/stderr,
 * plus one of slack (spec rule G3). */
#define SERVER_FIXED_FDS 8

/* Runs the broker until it is told to stop. Returns the process exit status:
 * 0 after an orderly shutdown, 1 for a startup or fatal runtime error. */
int server_run(const config_t *cfg);

#endif
