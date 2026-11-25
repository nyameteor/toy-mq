#include "buf.h"
#include "mqtest.h"

static void test_append_consume(void)
{
    buf_t b;
    buf_init(&b);
    ASSERT_EQ(buf_len(&b), 0);

    ASSERT_EQ(buf_append(&b, "hello", 5), 0);
    ASSERT_EQ(buf_append(&b, " world", 6), 0);
    ASSERT_EQ(buf_len(&b), 11);
    ASSERT_MEM_EQ(buf_ptr(&b), "hello world", 11);

    buf_consume(&b, 6);
    ASSERT_EQ(buf_len(&b), 5);
    ASSERT_MEM_EQ(buf_ptr(&b), "world", 5);

    buf_clear(&b);
    ASSERT_EQ(buf_len(&b), 0);
    buf_free(&b);
}

static void test_grows_and_compacts(void)
{
    buf_t b;
    buf_init(&b);
    /* Many small appends and consumes force growth and compaction. A plain
     * array is the reference for what the buffer must contain. */
    static unsigned char ref[32768];
    size_t ref_start = 0, ref_len = 0;
    for (int i = 0; i < 5000; i++) {
        unsigned char chunk[7];
        size_t n = (size_t)(i % 7) + 1;
        for (size_t k = 0; k < n; k++)
            chunk[k] = (unsigned char)(i + (int)k);
        ASSERT_EQ(buf_append(&b, chunk, n), 0);
        memcpy(ref + ref_start + ref_len, chunk, n);
        ref_len += n;

        if (i % 3 == 2) {
            size_t drop = ref_len / 2;
            buf_consume(&b, drop);
            ref_start += drop;
            ref_len -= drop;
        }
        ASSERT_EQ(buf_len(&b), ref_len);
        ASSERT_MEM_EQ(buf_ptr(&b), ref + ref_start, ref_len);
    }
    buf_free(&b);
}

static void test_large_buffer_is_released_when_empty(void)
{
    buf_t b;
    buf_init(&b);
    static unsigned char big[200 * 1024];
    ASSERT_EQ(buf_append(&b, big, sizeof big), 0);
    ASSERT_EQ(mq_live_allocs(), 1);
    buf_consume(&b, sizeof big);
    ASSERT_EQ(mq_live_allocs(), 0);   /* given back, not kept */
    ASSERT_EQ(buf_append(&b, "x", 1), 0);   /* and usable again */
    buf_free(&b);
}

static void test_append_failure_leaves_buffer_intact(void)
{
    buf_t b;
    buf_init(&b);
    ASSERT_EQ(buf_append(&b, "abc", 3), 0);

    static unsigned char big[4096];
    mq_alloc_fail_in = 0;
    ASSERT_EQ(buf_append(&b, big, sizeof big), -1);
    ASSERT_EQ(buf_len(&b), 3);
    ASSERT_MEM_EQ(buf_ptr(&b), "abc", 3);
    buf_free(&b);
}

int main(void)
{
    puts("test_buf");
    RUN(test_append_consume);
    RUN(test_grows_and_compacts);
    RUN(test_large_buffer_is_released_when_empty);
    RUN(test_append_failure_leaves_buffer_intact);
    puts("ok");
    return 0;
}
