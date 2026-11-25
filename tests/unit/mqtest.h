/* A tiny unit test harness: ASSERT macros and a runner that also checks that
 * every test freed everything it allocated through mem.h. */
#ifndef MQTEST_H
#define MQTEST_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mem.h"

#define ASSERT(cond)                                                          \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "%s:%d: ASSERT failed: %s\n", __FILE__, __LINE__, \
                    #cond);                                                   \
            exit(1);                                                          \
        }                                                                     \
    } while (0)

#define ASSERT_EQ(a, b)                                                       \
    do {                                                                      \
        long long a_ = (long long)(a), b_ = (long long)(b);                   \
        if (a_ != b_) {                                                       \
            fprintf(stderr, "%s:%d: ASSERT_EQ failed: %s = %lld, %s = %lld\n", \
                    __FILE__, __LINE__, #a, a_, #b, b_);                      \
            exit(1);                                                          \
        }                                                                     \
    } while (0)

#define ASSERT_MEM_EQ(a, b, n)                                                \
    do {                                                                      \
        if (memcmp((a), (b), (n)) != 0) {                                     \
            fprintf(stderr, "%s:%d: ASSERT_MEM_EQ failed: %s vs %s\n",        \
                    __FILE__, __LINE__, #a, #b);                              \
            exit(1);                                                          \
        }                                                                     \
    } while (0)

/* Runs a test, then checks for leaks (every mq_malloc matched by mq_free). */
#define RUN(fn)                                                               \
    do {                                                                      \
        printf("  %s\n", #fn);                                                \
        fn();                                                                 \
        mq_alloc_fail_in = -1;                                                \
        if (mq_live_allocs() != 0) {                                          \
            fprintf(stderr, "%s: leaked %ld allocation(s)\n", #fn,            \
                    mq_live_allocs());                                        \
            exit(1);                                                          \
        }                                                                     \
    } while (0)

#endif
