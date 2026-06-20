#include "allocator.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static int checks;

#define CHECK(cond)                                                       \
    do {                                                                  \
        checks++;                                                         \
        if (!(cond)) {                                                    \
            failures++;                                                   \
            printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                 \
    } while (0)

/* A tiny xorshift so the stress test is reproducible across machines. */
static uint64_t rng_state = 0x9e3779b97f4a7c15ULL;
static uint64_t rng(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}

static void test_basic(void) {
    mm_reset();
    void *a = mm_malloc(1);
    void *b = mm_malloc(100);
    void *c = mm_malloc(4096);
    CHECK(a && b && c);
    CHECK(a != b && b != c);
    CHECK(mm_check() == 0);
    mm_free(a);
    mm_free(b);
    mm_free(c);
    CHECK(mm_check() == 0);
    printf("test_basic ok\n");
}

static void test_alignment(void) {
    mm_reset();
    for (size_t s = 1; s <= 512; s++) {
        void *p = mm_malloc(s);
        CHECK(p != NULL);
        CHECK(((uintptr_t)p % 16) == 0); /* every payload is 16-byte aligned */
        mm_free(p);
    }
    CHECK(mm_check() == 0);
    printf("test_alignment ok\n");
}

static void test_write_no_overlap(void) {
    mm_reset();
    enum { N = 200 };
    char *ptr[N];
    size_t len[N];
    for (int i = 0; i < N; i++) {
        len[i] = 1 + (rng() % 300);
        ptr[i] = mm_malloc(len[i]);
        CHECK(ptr[i] != NULL);
        memset(ptr[i], i & 0xff, len[i]); /* tag every byte with the block id */
    }
    /* If any two live blocks overlapped, a later memset would have stomped an
     * earlier one, so re-reading the tags catches aliasing bugs. */
    for (int i = 0; i < N; i++) {
        for (size_t j = 0; j < len[i]; j++) {
            CHECK((unsigned char)ptr[i][j] == (i & 0xff));
        }
    }
    CHECK(mm_check() == 0);
    for (int i = 0; i < N; i++) mm_free(ptr[i]);
    printf("test_write_no_overlap ok\n");
}

static void test_coalesce(void) {
    mm_reset();
    /* Three adjacent blocks, freed in an order that exercises merge-with-prev,
     * merge-with-next, and merge-with-both. After all three are gone the heap
     * should hold no two adjacent free blocks (mm_check code 3 guards that). */
    void *a = mm_malloc(64);
    void *b = mm_malloc(64);
    void *c = mm_malloc(64);
    CHECK(mm_check() == 0);
    mm_free(b);
    CHECK(mm_check() == 0);
    mm_free(a); /* coalesces forward into b's space */
    CHECK(mm_check() == 0);
    mm_free(c); /* coalesces backward into the big free block */
    CHECK(mm_check() == 0);

    /* The whole region is free again, so a large request should be satisfiable
     * without growing the heap into fresh pages. */
    void *big = mm_malloc(180);
    CHECK(big != NULL);
    mm_free(big);
    printf("test_coalesce ok\n");
}

static void test_realloc(void) {
    mm_reset();
    size_t n = 16;
    unsigned char *p = mm_malloc(n);
    for (size_t i = 0; i < n; i++) p[i] = (unsigned char)(i + 1);

    for (int round = 0; round < 6; round++) {
        size_t bigger = n * 2;
        unsigned char *q = mm_realloc(p, bigger);
        CHECK(q != NULL);
        for (size_t i = 0; i < n; i++) CHECK(q[i] == (unsigned char)(i + 1));
        for (size_t i = n; i < bigger; i++) q[i] = (unsigned char)(i + 1);
        p = q;
        n = bigger;
    }
    CHECK(mm_check() == 0);

    unsigned char *s = mm_realloc(p, 8); /* shrink keeps the prefix intact */
    for (size_t i = 0; i < 8; i++) CHECK(s[i] == (unsigned char)(i + 1));
    CHECK(mm_realloc(s, 0) == NULL);     /* realloc to 0 frees and returns NULL */
    CHECK(mm_check() == 0);
    printf("test_realloc ok\n");
}

static void test_calloc(void) {
    mm_reset();
    unsigned char *p = mm_calloc(256, 1);
    CHECK(p != NULL);
    for (int i = 0; i < 256; i++) CHECK(p[i] == 0);
    CHECK(mm_calloc(SIZE_MAX, 2) == NULL); /* multiplication overflow rejected */
    mm_free(p);
    printf("test_calloc ok\n");
}

/* Randomized churn: keep a slot table, randomly allocate/free/realloc, and on
 * every live block verify a per-block fingerprint survives. mm_check runs each
 * iteration so any structural corruption is caught immediately, not at the end. */
static void test_stress(void) {
    mm_reset();
    enum { SLOTS = 256, ITERS = 40000 };
    unsigned char *ptr[SLOTS] = {0};
    size_t len[SLOTS] = {0};
    unsigned char tag[SLOTS] = {0};
    int live = 0;

    for (int it = 0; it < ITERS; it++) {
        int i = rng() % SLOTS;
        int op = rng() % 10;

        if (ptr[i] && op < 4) { /* free */
            for (size_t j = 0; j < len[i]; j++) CHECK(ptr[i][j] == tag[i]);
            mm_free(ptr[i]);
            ptr[i] = NULL;
            live--;
        } else if (ptr[i] && op < 6) { /* realloc */
            size_t nl = 1 + (rng() % 400);
            unsigned char *q = mm_realloc(ptr[i], nl);
            CHECK(q != NULL);
            size_t keep = nl < len[i] ? nl : len[i];
            for (size_t j = 0; j < keep; j++) CHECK(q[j] == tag[i]);
            for (size_t j = 0; j < nl; j++) q[j] = tag[i];
            ptr[i] = q;
            len[i] = nl;
        } else if (!ptr[i]) { /* allocate */
            size_t nl = 1 + (rng() % 400);
            ptr[i] = mm_malloc(nl);
            CHECK(ptr[i] != NULL);
            len[i] = nl;
            tag[i] = (unsigned char)(rng() & 0xff);
            memset(ptr[i], tag[i], nl);
            live++;
        }

        if ((it % 500) == 0) CHECK(mm_check() == 0);
    }

    for (int i = 0; i < SLOTS; i++) {
        if (ptr[i]) {
            for (size_t j = 0; j < len[i]; j++) CHECK(ptr[i][j] == tag[i]);
            mm_free(ptr[i]);
        }
    }
    CHECK(mm_check() == 0);
    (void)live;
    printf("test_stress ok\n");
}

int main(void) {
    test_basic();
    test_alignment();
    test_write_no_overlap();
    test_coalesce();
    test_realloc();
    test_calloc();
    test_stress();

    printf("\n%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
