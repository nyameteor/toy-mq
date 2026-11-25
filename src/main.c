/* mq-server: argument parsing and configuration checks (spec rules G1-G3, S10). */

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#include "server.h"

#define EXIT_USAGE 2

#define KIB ((size_t)1024)
#define MIB (KIB * 1024)

static void usage(FILE *f)
{
    fputs("usage: mq-server [options]\n"
          "  -a addr   IPv4 address to listen on        (default 127.0.0.1)\n"
          "  -p port   TCP port, 0 for a free port      (default 7878)\n"
          "  -m n      maximum connections              (default 256)\n"
          "  -c n      maximum queued messages          (default 1024)\n"
          "  -b bytes  maximum queued payload bytes     (default 64M)\n"
          "  -s bytes  maximum message size             (default 1M)\n"
          "  -i bytes  maximum in-progress PUSH bytes   (default 16M)\n"
          "  -o bytes  output buffer limit per client   (default 8M)\n"
          "  -t ms     shutdown flush timeout           (default 2000)\n"
          "  -h        show this help\n"
          "Sizes accept K, M and G suffixes.\n",
          f);
}

/* Parses a non-negative integer, with an optional K, M or G suffix when
 * allow_suffix is set. Returns false on any other input or on overflow. */
static bool parse_number(const char *s, bool allow_suffix, size_t *out)
{
    if (!isdigit((unsigned char)*s))
        return false;
    errno = 0;
    char *end;
    unsigned long long v = strtoull(s, &end, 10);
    if (errno != 0)
        return false;

    unsigned long long mult = 1;
    if (allow_suffix && *end != '\0') {
        switch (*end) {
        case 'k': case 'K': mult = 1ULL << 10; break;
        case 'm': case 'M': mult = 1ULL << 20; break;
        case 'g': case 'G': mult = 1ULL << 30; break;
        default: return false;
        }
        end++;
    }
    if (*end != '\0')
        return false;
    if (v > ULLONG_MAX / mult)
        return false;
    v *= mult;
    if (v > SIZE_MAX)
        return false;
    *out = (size_t)v;
    return true;
}

static int config_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static int config_error(const char *fmt, ...)
{
    va_list ap;
    fputs("mq-server: ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    return EXIT_USAGE;
}

/* Reads one numeric option into *dst. Zero is rejected unless allow_zero. */
static bool read_option(int opt, const char *arg, bool allow_suffix, bool allow_zero,
                        size_t *dst)
{
    size_t v;
    if (!parse_number(arg, allow_suffix, &v) || (v == 0 && !allow_zero)) {
        config_error("invalid value for -%c: '%s'", opt, arg);
        return false;
    }
    *dst = v;
    return true;
}

/* G2 and G3. Returns 0 if the configuration is usable, else an exit status. */
static int check_config(const config_t *c)
{
    if (c->max_message_size > c->max_queue_bytes)
        return config_error("max_message_size (-s) must not exceed max_queue_bytes (-b)");
    if (c->max_message_size > c->max_inflight_bytes)
        return config_error("max_message_size (-s) must not exceed max_inflight_bytes (-i)");
    if (c->max_message_size > SIZE_MAX - KIB || c->out_limit < c->max_message_size + KIB)
        return config_error("out_limit (-o) must be at least max_message_size (-s) plus 1K");

    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY) {
        size_t need = c->max_connections + SERVER_FIXED_FDS;
        if (c->max_connections > SIZE_MAX - SERVER_FIXED_FDS || need > rl.rlim_cur)
            return config_error("max_connections (-m) %zu needs about %zu file descriptors, "
                                "but the soft limit (ulimit -n) is %llu",
                                c->max_connections, need,
                                (unsigned long long)rl.rlim_cur);
    }
    return 0;
}

int main(int argc, char **argv)
{
    config_t cfg = {
        .bind_addr = "127.0.0.1",
        .port = 7878,
        .max_connections = 256,
        .max_queue_messages = 1024,
        .max_queue_bytes = 64 * MIB,
        .max_message_size = 1 * MIB,
        .max_inflight_bytes = 16 * MIB,
        .out_limit = 8 * MIB,
        .shutdown_timeout_ms = 2000,
    };

    int opt;
    while ((opt = getopt(argc, argv, "a:p:m:c:b:s:i:o:t:h")) != -1) {
        size_t v = 0;
        switch (opt) {
        case 'a':
            cfg.bind_addr = optarg;
            break;
        case 'p':
            if (!read_option(opt, optarg, false, true, &v))
                return EXIT_USAGE;
            if (v > 65535)
                return config_error("invalid value for -p: '%s'", optarg);
            cfg.port = (uint16_t)v;
            break;
        case 'm':
            if (!read_option(opt, optarg, false, false, &cfg.max_connections))
                return EXIT_USAGE;
            break;
        case 'c':
            if (!read_option(opt, optarg, false, false, &cfg.max_queue_messages))
                return EXIT_USAGE;
            break;
        case 'b':
            if (!read_option(opt, optarg, true, false, &cfg.max_queue_bytes))
                return EXIT_USAGE;
            break;
        case 's':
            if (!read_option(opt, optarg, true, false, &cfg.max_message_size))
                return EXIT_USAGE;
            break;
        case 'i':
            if (!read_option(opt, optarg, true, false, &cfg.max_inflight_bytes))
                return EXIT_USAGE;
            break;
        case 'o':
            if (!read_option(opt, optarg, true, false, &cfg.out_limit))
                return EXIT_USAGE;
            break;
        case 't':
            if (!read_option(opt, optarg, false, false, &cfg.shutdown_timeout_ms))
                return EXIT_USAGE;
            break;
        case 'h':
            usage(stdout);
            return 0;
        default:
            usage(stderr);
            return EXIT_USAGE;
        }
    }
    if (optind != argc) {
        usage(stderr);
        return EXIT_USAGE;
    }

    int rc = check_config(&cfg);
    if (rc != 0)
        return rc;

    return server_run(&cfg);
}
