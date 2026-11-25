#include "server.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "broker.h"
#include "conn.h"
#include "mem.h"

#define MAX_EVENTS  64
#define READ_BUDGET (64 * 1024)   /* bytes read from one connection per event (C4) */
#define READ_CHUNK  (16 * 1024)

enum { TAG_LISTEN = 1, TAG_SIGNAL, TAG_CONN };
static int tag_listen = TAG_LISTEN;
static int tag_signal = TAG_SIGNAL;

typedef struct {
    config_t  cfg;
    int       ep;
    int       listen_fd;
    int       signal_fd;
    int       spare_fd;   /* closed and reopened to survive EMFILE (A3) */
    broker_t *broker;
    app_t     app;
    bool      shutting_down;
    bool      force_exit;   /* a second signal arrived during shutdown (S8) */
    long long deadline_ms;
} server_t;

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void logf_(const char *fmt, ...)
{
    va_list ap;
    fputs("mq-server: ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    fflush(stderr);
}

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---- epoll interest -------------------------------------------------- */

/* The interest set for each state (spec: "Interest set per state"). */
static uint32_t wanted_events(const conn_t *c)
{
    uint32_t ev = 0;
    switch (c->state) {
    case CONN_OPEN:
        ev = (uint32_t)EPOLLIN;
        break;
    case CONN_WAITING:
        /* Keep watching for a disconnect even when reading is paused (B8). */
        ev = (uint32_t)EPOLLRDHUP;
        if (buf_len(&c->in) < CONN_WAIT_INPUT_LIMIT)
            ev |= (uint32_t)EPOLLIN;
        break;
    case CONN_CLOSING:
        break;
    case CONN_CLOSED:
        return 0;
    }
    /* EPOLLOUT with nothing to write would make the loop spin. */
    if (buf_len(&c->out) > 0)
        ev |= (uint32_t)EPOLLOUT;
    return ev;
}

static void update_interest(conn_t *c, int ep)
{
    uint32_t want = wanted_events(c);
    if (want == c->events)
        return;
    struct epoll_event ev = { .events = want, .data.ptr = c };
    if (epoll_ctl(ep, EPOLL_CTL_MOD, c->fd, &ev) < 0) {
        logf_("epoll_ctl(MOD): %s", strerror(errno));
        conn_fail(c);
        return;
    }
    c->events = want;
}

/* ---- connection I/O -------------------------------------------------- */

/* Writes as much of `out` as the socket takes (W1, W3). */
static void flush_out(conn_t *c)
{
    while (buf_len(&c->out) > 0) {
        ssize_t n = send(c->fd, buf_ptr(&c->out), buf_len(&c->out), MSG_NOSIGNAL);
        if (n > 0) {
            buf_consume(&c->out, (size_t)n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return;
        conn_fail(c);   /* EPIPE, ECONNRESET, ... */
        return;
    }
}

/* Reads up to the per-event budget (C4, B8). */
static void read_in(conn_t *c)
{
    unsigned char chunk[READ_CHUNK];
    size_t budget = READ_BUDGET;

    while (budget > 0) {
        if (c->state == CONN_WAITING && buf_len(&c->in) >= CONN_WAIT_INPUT_LIMIT)
            break;
        size_t want = budget < sizeof chunk ? budget : sizeof chunk;
        ssize_t n = read(c->fd, chunk, want);
        if (n > 0) {
            if (conn_input(c, chunk, (size_t)n) < 0)
                return;
            budget -= (size_t)n;
            continue;
        }
        if (n == 0) {
            conn_eof(c);
            return;
        }
        if (errno == EINTR)
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            break;
        conn_fail(c);   /* ECONNRESET, ... (C9) */
        return;
    }
    conn_run(c);
}

/* Steps every connection goes through after it was touched: try to write at
 * once, close if finished, and refresh the epoll interest. */
static void settle(server_t *s, conn_t *c)
{
    if (c->state == CONN_CLOSED)
        return;
    flush_out(c);
    if (c->state == CONN_CLOSED)
        return;
    if (conn_done_closing(c)) {
        conn_fail(c);
        return;
    }
    update_interest(c, s->ep);
}

static void on_conn_event(server_t *s, conn_t *c, uint32_t ev)
{
    if (c->state == CONN_CLOSED)
        return;
    if (ev & (uint32_t)(EPOLLERR | EPOLLHUP)) {
        conn_fail(c);
        return;
    }
    if (c->state == CONN_WAITING && (ev & (uint32_t)EPOLLRDHUP))
        conn_eof(c);   /* works even while reading is paused (B8, C8) */
    else if (ev & (uint32_t)EPOLLIN)
        read_in(c);
    settle(s, c);
}

/* Connections that got buffered input from a handoff (B6). Newly pending ones
 * wait for the next iteration. */
static void run_pending(server_t *s)
{
    dlist_t batch;
    dlist_init(&batch);
    app_take_pending(&s->app, &batch);
    conn_t *c;
    while ((c = conn_pop_pending(&batch)) != NULL) {
        conn_run(c);
        settle(s, c);
    }
}

static void reap_closed(server_t *s)
{
    conn_t *c;
    while ((c = app_pop_closed(&s->app)) != NULL) {
        if (c->fd >= 0)
            close(c->fd);   /* also removes it from the epoll set */
        conn_destroy(c);
    }
}

/* ---- accepting ------------------------------------------------------- */

static void reject_connection(int fd)
{
    static const char msg[] = "ERR too many connections\r\n";
    (void)send(fd, msg, sizeof msg - 1, MSG_NOSIGNAL | MSG_DONTWAIT);
    close(fd);
}

static void adopt_connection(server_t *s, int fd)
{
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);

    conn_t *c = conn_new(&s->app, fd);
    if (!c) {
        logf_("out of memory: dropping a new connection");
        close(fd);
        return;
    }
    c->tag = TAG_CONN;
    c->events = (uint32_t)EPOLLIN;
    struct epoll_event ev = { .events = c->events, .data.ptr = c };
    if (epoll_ctl(s->ep, EPOLL_CTL_ADD, fd, &ev) < 0) {
        logf_("epoll_ctl(ADD): %s", strerror(errno));
        conn_fail(c);   /* reaped later, which closes the fd */
    }
}

/* Out of fds (A3). Without this, the pending connection keeps the listening
 * socket readable and the loop spins. Free the spare fd, accept and drop what
 * is waiting, then get the spare back. */
static void handle_fd_exhaustion(server_t *s)
{
    if (s->spare_fd < 0) {
        logf_("accept: out of file descriptors, no spare to recover with");
        return;
    }
    close(s->spare_fd);
    s->spare_fd = -1;
    size_t dropped = 0;
    for (;;) {
        int fd = accept4(s->listen_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0)
            break;
        close(fd);
        dropped++;
    }
    s->spare_fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    logf_("out of file descriptors: dropped %zu pending connection(s)", dropped);
}

static void accept_loop(server_t *s)
{
    for (;;) {
        int fd = accept4(s->listen_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EINTR || errno == ECONNABORTED || errno == EPROTO)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return;
            if (errno == EMFILE || errno == ENFILE) {
                handle_fd_exhaustion(s);
                return;
            }
            logf_("accept: %s", strerror(errno));
            return;
        }
        if (s->app.nconns >= s->cfg.max_connections) {
            reject_connection(fd);   /* A2 */
            continue;
        }
        adopt_connection(s, fd);
    }
}

/* ---- shutdown -------------------------------------------------------- */

/* S2-S5: stop accepting, tell waiters, stop reading, drop the queue. */
static void begin_shutdown(server_t *s)
{
    logf_("signal received, shutting down");
    s->shutting_down = true;
    s->deadline_ms = now_ms() + (long long)s->cfg.shutdown_timeout_ms;

    if (s->listen_fd >= 0) {
        epoll_ctl(s->ep, EPOLL_CTL_DEL, s->listen_fd, NULL);
        close(s->listen_fd);
        s->listen_fd = -1;
    }

    for (dlist_t *n = s->app.all.next; n != &s->app.all; n = n->next) {
        conn_t *c = container_of(n, conn_t, all_node);
        conn_begin_shutdown(c);
        settle(s, c);
    }

    size_t discarded = 0;
    msg_t *m;
    while ((m = broker_pop(s->broker)) != NULL) {
        msg_free(m);
        discarded++;
    }
    logf_("discarded %zu queued message(s)", discarded);
}

static void on_signal(server_t *s)
{
    struct signalfd_siginfo si;
    while (read(s->signal_fd, &si, sizeof si) == (ssize_t)sizeof si) {
        if (!s->shutting_down)
            begin_shutdown(s);
        else
            s->force_exit = true;   /* S8 */
    }
}

/* ---- setup and main loop --------------------------------------------- */

static int open_listener(const config_t *cfg)
{
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        logf_("socket: %s", strerror(errno));
        return -1;
    }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(cfg->port);
    if (inet_pton(AF_INET, cfg->bind_addr, &addr.sin_addr) != 1) {
        logf_("invalid IPv4 address: %s", cfg->bind_addr);
        close(fd);
        return -1;
    }
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        logf_("bind %s:%u: %s", cfg->bind_addr, (unsigned)cfg->port, strerror(errno));
        close(fd);
        return -1;
    }
    if (listen(fd, SOMAXCONN) < 0) {
        logf_("listen: %s", strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static int open_signalfd(void)
{
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);
    /* Blocked, so they are only ever seen through the signalfd (S1). */
    if (sigprocmask(SIG_BLOCK, &mask, NULL) < 0) {
        logf_("sigprocmask: %s", strerror(errno));
        return -1;
    }
    int fd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
    if (fd < 0)
        logf_("signalfd: %s", strerror(errno));
    return fd;
}

static int epoll_add(int ep, int fd, void *data)
{
    struct epoll_event ev = { .events = (uint32_t)EPOLLIN, .data.ptr = data };
    if (epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev) < 0) {
        logf_("epoll_ctl(ADD): %s", strerror(errno));
        return -1;
    }
    return 0;
}

/* The loop proper. Returns 0 after shutdown, 1 on a fatal error. */
static int event_loop(server_t *s)
{
    struct epoll_event events[MAX_EVENTS];

    for (;;) {
        int timeout = -1;
        if (!dlist_empty(&s->app.pending)) {
            timeout = 0;
        } else if (s->shutting_down) {
            long long left = s->deadline_ms - now_ms();
            timeout = left <= 0 ? 0 : (left > INT_MAX ? INT_MAX : (int)left);
        }

        int n = epoll_wait(s->ep, events, MAX_EVENTS, timeout);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            logf_("epoll_wait: %s", strerror(errno));
            return 1;
        }

        for (int i = 0; i < n; i++) {
            int tag = *(int *)events[i].data.ptr;
            switch (tag) {
            case TAG_LISTEN:
                accept_loop(s);
                break;
            case TAG_SIGNAL:
                on_signal(s);
                break;
            case TAG_CONN:
                on_conn_event(s, events[i].data.ptr, events[i].events);
                break;
            }
        }

        run_pending(s);
        reap_closed(s);
        app_check_invariants(&s->app);

        if (s->force_exit)
            return 0;
        if (s->shutting_down &&
            (s->app.nconns == 0 || now_ms() >= s->deadline_ms))
            return 0;
    }
}

int server_run(const config_t *cfg)
{
    server_t s;
    memset(&s, 0, sizeof s);
    s.cfg = *cfg;
    s.ep = s.listen_fd = s.signal_fd = s.spare_fd = -1;
    int status = 1;

    struct sigaction ign;
    memset(&ign, 0, sizeof ign);
    ign.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &ign, NULL);   /* W3 */

    s.broker = broker_new(cfg->max_queue_messages, cfg->max_queue_bytes);
    if (!s.broker) {
        logf_("out of memory");
        return 1;
    }
    app_init(&s.app, s.broker, cfg->max_message_size, cfg->max_inflight_bytes,
             cfg->out_limit);

    s.ep = epoll_create1(EPOLL_CLOEXEC);
    if (s.ep < 0) {
        logf_("epoll_create1: %s", strerror(errno));
        goto out;
    }
    s.signal_fd = open_signalfd();
    if (s.signal_fd < 0)
        goto out;
    s.listen_fd = open_listener(cfg);
    if (s.listen_fd < 0)
        goto out;
    s.spare_fd = open("/dev/null", O_RDONLY | O_CLOEXEC);

    if (epoll_add(s.ep, s.signal_fd, &tag_signal) < 0 ||
        epoll_add(s.ep, s.listen_fd, &tag_listen) < 0)
        goto out;

    struct sockaddr_in bound;
    socklen_t blen = sizeof bound;
    unsigned port = cfg->port;
    if (getsockname(s.listen_fd, (struct sockaddr *)&bound, &blen) == 0)
        port = ntohs(bound.sin_port);
    logf_("listening on %s:%u", cfg->bind_addr, port);

    status = event_loop(&s);

    /* Connections still open here ran out of time to flush (S7). */
    size_t dropped = 0;
    for (dlist_t *n = s.app.all.next; n != &s.app.all; n = n->next) {
        conn_t *c = container_of(n, conn_t, all_node);
        if (c->state != CONN_CLOSED) {
            dropped++;
            conn_fail(c);
        }
    }
    reap_closed(&s);
    if (dropped)
        logf_("dropped %zu connection(s) with unsent output", dropped);

out:
    if (s.listen_fd >= 0)
        close(s.listen_fd);
    if (s.signal_fd >= 0)
        close(s.signal_fd);
    if (s.spare_fd >= 0)
        close(s.spare_fd);
    if (s.ep >= 0)
        close(s.ep);

    msg_t *m;
    while ((m = broker_pop(s.broker)) != NULL)
        msg_free(m);
    broker_free(s.broker);

    long live = mq_live_allocs();   /* S9 */
    if (live != 0)
        logf_("BUG: %ld allocation(s) not freed at exit", live);
    return status;
}
