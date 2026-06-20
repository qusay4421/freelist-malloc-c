#include "allocator.h"

#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>

/*
 * Explicit free-list allocator with boundary-tag coalescing.
 *
 * Every block carries an 8-byte header and an 8-byte footer that both store
 * (size | allocated-bit). The footer is what makes coalescing O(1): to find
 * the block physically before us we read the footer sitting just below our
 * header, which tells us its size, so we can step back without scanning.
 *
 * Free blocks additionally store two pointers (prev/next) inside their unused
 * payload, threading them onto a doubly linked free list. Allocation is
 * first-fit over that list; freeing coalesces with physical neighbours and
 * re-inserts the merged block at the list head (LIFO).
 *
 * The heap itself is a single large virtual reservation from mmap with a
 * hand-rolled "brk" pointer, so the address space stays contiguous and the
 * boundary-tag arithmetic is always valid.
 */

#define WSIZE 8                /* word / header / footer size */
#define DSIZE 16               /* alignment and minimum payload step */
#define MIN_BLOCK (2 * DSIZE)  /* header + 2 link words + footer */
#define CHUNK (1 << 12)        /* heap grows by at least this many bytes */
#define HEAP_CAP ((size_t)1 << 30) /* virtual reservation; pages are lazy */

#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define ALIGN(n) (((n) + (DSIZE - 1)) & ~(size_t)(DSIZE - 1))

#define PACK(size, alloc) ((size) | (alloc))
#define GET(p) (*(uintptr_t *)(p))
#define PUT(p, val) (*(uintptr_t *)(p) = (uintptr_t)(val))

#define GET_SIZE(p) (GET(p) & ~(uintptr_t)0x7)
#define GET_ALLOC(p) (GET(p) & 0x1)

#define HDRP(bp) ((char *)(bp) - WSIZE)
#define FTRP(bp) ((char *)(bp) + GET_SIZE(HDRP(bp)) - DSIZE)
#define NEXT_BLKP(bp) ((char *)(bp) + GET_SIZE(HDRP(bp)))
#define PREV_BLKP(bp) ((char *)(bp) - GET_SIZE((char *)(bp) - DSIZE))

/* Free-list links live in the first two words of a free block's payload. */
#define NEXT_FREE(bp) (*(char **)(bp))
#define PREV_FREE(bp) (*(char **)((char *)(bp) + WSIZE))

static char *heap_base;  /* start of the mmap reservation */
static char *heap_brk;   /* first unused byte (our software brk) */
static char *heap_cap;   /* one past the reservation */
static char *heap_listp; /* prologue payload */
static char *free_listp; /* head of explicit free list, or NULL */

/* Bump the software brk. Returns the old break (start of new space) or NULL
 * if the reservation is exhausted. */
static void *heap_sbrk(size_t bytes) {
    if (heap_brk + bytes > heap_cap) return NULL;
    void *old = heap_brk;
    heap_brk += bytes;
    return old;
}

static void insert_free(char *bp) {
    NEXT_FREE(bp) = free_listp;
    PREV_FREE(bp) = NULL;
    if (free_listp) PREV_FREE(free_listp) = bp;
    free_listp = bp;
}

static void remove_free(char *bp) {
    char *prev = PREV_FREE(bp);
    char *next = NEXT_FREE(bp);
    if (prev) NEXT_FREE(prev) = next;
    else free_listp = next;
    if (next) PREV_FREE(next) = prev;
}

/* Merge bp with any free physical neighbours, fixing the free list, and
 * return the resulting (still free, not yet inserted) block. */
static char *coalesce(char *bp) {
    size_t prev_alloc = GET_ALLOC(FTRP(PREV_BLKP(bp)));
    size_t next_alloc = GET_ALLOC(HDRP(NEXT_BLKP(bp)));
    size_t size = GET_SIZE(HDRP(bp));

    if (prev_alloc && next_alloc) {
        return bp;
    } else if (prev_alloc && !next_alloc) {
        remove_free(NEXT_BLKP(bp));
        size += GET_SIZE(HDRP(NEXT_BLKP(bp)));
        PUT(HDRP(bp), PACK(size, 0));
        PUT(FTRP(bp), PACK(size, 0));
    } else if (!prev_alloc && next_alloc) {
        remove_free(PREV_BLKP(bp));
        size += GET_SIZE(HDRP(PREV_BLKP(bp)));
        bp = PREV_BLKP(bp);
        PUT(HDRP(bp), PACK(size, 0));
        PUT(FTRP(bp), PACK(size, 0));
    } else {
        remove_free(PREV_BLKP(bp));
        remove_free(NEXT_BLKP(bp));
        size += GET_SIZE(HDRP(PREV_BLKP(bp))) + GET_SIZE(HDRP(NEXT_BLKP(bp)));
        bp = PREV_BLKP(bp);
        PUT(HDRP(bp), PACK(size, 0));
        PUT(FTRP(bp), PACK(size, 0));
    }
    return bp;
}

/* Grow the heap by `bytes` (rounded to alignment), turning the old epilogue
 * slot into a fresh free block and writing a new epilogue past it. */
static char *extend_heap(size_t bytes) {
    size_t size = ALIGN(bytes);
    char *bp = heap_sbrk(size);
    if (!bp) return NULL;

    PUT(HDRP(bp), PACK(size, 0));        /* reuse old epilogue as new header */
    PUT(FTRP(bp), PACK(size, 0));
    PUT(HDRP(NEXT_BLKP(bp)), PACK(0, 1)); /* new epilogue */

    bp = coalesce(bp);
    insert_free(bp);
    return bp;
}

static int mm_init(void) {
    if (heap_base) return 0;

    heap_base = mmap(NULL, HEAP_CAP, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (heap_base == MAP_FAILED) {
        heap_base = NULL;
        return -1;
    }
    heap_brk = heap_base;
    heap_cap = heap_base + HEAP_CAP;
    free_listp = NULL;

    char *p = heap_sbrk(4 * WSIZE);
    PUT(p + 0 * WSIZE, 0);                    /* alignment padding */
    PUT(p + 1 * WSIZE, PACK(DSIZE, 1));       /* prologue header */
    PUT(p + 2 * WSIZE, PACK(DSIZE, 1));       /* prologue footer */
    PUT(p + 3 * WSIZE, PACK(0, 1));           /* epilogue header */
    heap_listp = p + 2 * WSIZE;

    return extend_heap(CHUNK) ? 0 : -1;
}

static char *find_fit(size_t asize) {
    for (char *bp = free_listp; bp; bp = NEXT_FREE(bp)) {
        if (asize <= GET_SIZE(HDRP(bp))) return bp;
    }
    return NULL;
}

/* Place an `asize` request inside free block bp, splitting off the remainder
 * as a new free block when the leftover is big enough to be usable. */
static void place(char *bp, size_t asize) {
    size_t csize = GET_SIZE(HDRP(bp));
    remove_free(bp);

    if (csize - asize >= MIN_BLOCK) {
        PUT(HDRP(bp), PACK(asize, 1));
        PUT(FTRP(bp), PACK(asize, 1));
        char *rest = NEXT_BLKP(bp);
        PUT(HDRP(rest), PACK(csize - asize, 0));
        PUT(FTRP(rest), PACK(csize - asize, 0));
        insert_free(rest);
    } else {
        PUT(HDRP(bp), PACK(csize, 1));
        PUT(FTRP(bp), PACK(csize, 1));
    }
}

void *mm_malloc(size_t size) {
    if (size == 0) return NULL;
    if (!heap_base && mm_init() < 0) return NULL;

    /* Round up so the block holds the payload plus its header+footer, never
     * below the minimum that can later hold the two free-list links. */
    size_t asize = MAX(MIN_BLOCK, ALIGN(size + DSIZE));

    char *bp = find_fit(asize);
    if (!bp) {
        bp = extend_heap(MAX(asize, CHUNK));
        if (!bp) return NULL;
    }
    place(bp, asize);
    return bp;
}

void mm_free(void *ptr) {
    if (!ptr) return;
    size_t size = GET_SIZE(HDRP(ptr));
    PUT(HDRP(ptr), PACK(size, 0));
    PUT(FTRP(ptr), PACK(size, 0));
    insert_free(coalesce(ptr));
}

void *mm_realloc(void *ptr, size_t size) {
    if (!ptr) return mm_malloc(size);
    if (size == 0) {
        mm_free(ptr);
        return NULL;
    }

    size_t asize = MAX(MIN_BLOCK, ALIGN(size + DSIZE));
    size_t old = GET_SIZE(HDRP(ptr));

    /* Shrinking (or same bucket): keep the block, split off any usable tail. */
    if (asize <= old) {
        if (old - asize >= MIN_BLOCK) {
            PUT(HDRP(ptr), PACK(asize, 1));
            PUT(FTRP(ptr), PACK(asize, 1));
            char *rest = NEXT_BLKP(ptr);
            PUT(HDRP(rest), PACK(old - asize, 0));
            PUT(FTRP(rest), PACK(old - asize, 0));
            insert_free(coalesce(rest));
        }
        return ptr;
    }

    /* Grow in place if the next block is free and the pair is large enough.
     * This avoids a copy for the common append-and-grow pattern. */
    char *next = NEXT_BLKP(ptr);
    if (!GET_ALLOC(HDRP(next)) && old + GET_SIZE(HDRP(next)) >= asize) {
        size_t merged = old + GET_SIZE(HDRP(next));
        remove_free(next);
        if (merged - asize >= MIN_BLOCK) {
            PUT(HDRP(ptr), PACK(asize, 1));
            PUT(FTRP(ptr), PACK(asize, 1));
            char *rest = NEXT_BLKP(ptr);
            PUT(HDRP(rest), PACK(merged - asize, 0));
            PUT(FTRP(rest), PACK(merged - asize, 0));
            insert_free(rest);
        } else {
            PUT(HDRP(ptr), PACK(merged, 1));
            PUT(FTRP(ptr), PACK(merged, 1));
        }
        return ptr;
    }

    void *np = mm_malloc(size);
    if (!np) return NULL;
    memcpy(np, ptr, old - DSIZE); /* old payload = block size minus overhead */
    mm_free(ptr);
    return np;
}

void *mm_calloc(size_t nmemb, size_t size) {
    if (nmemb && size > SIZE_MAX / nmemb) return NULL; /* overflow guard */
    size_t total = nmemb * size;
    void *p = mm_malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void mm_reset(void) {
    if (heap_base) munmap(heap_base, HEAP_CAP);
    heap_base = heap_brk = heap_cap = heap_listp = free_listp = NULL;
}

int mm_check(void) {
    if (!heap_base) return 0;

    size_t free_in_heap = 0;
    char *prev = NULL;
    for (char *bp = heap_listp; GET_SIZE(HDRP(bp)) > 0; bp = NEXT_BLKP(bp)) {
        if (((uintptr_t)bp % DSIZE) != 0) return 1;           /* misaligned */
        if (GET(HDRP(bp)) != GET(FTRP(bp))) return 2;         /* header != footer */
        if (!GET_ALLOC(HDRP(bp))) {
            free_in_heap++;
            if (prev && !GET_ALLOC(HDRP(prev))) return 3;     /* uncoalesced pair */
        }
        prev = bp;
    }

    size_t free_in_list = 0;
    for (char *bp = free_listp; bp; bp = NEXT_FREE(bp)) {
        if (GET_ALLOC(HDRP(bp))) return 4;                    /* allocated on free list */
        if ((char *)bp < heap_listp || (char *)bp >= heap_brk) return 5;
        free_in_list++;
    }
    if (free_in_heap != free_in_list) return 6;               /* counts disagree */
    return 0;
}
