#ifndef ALLOCATOR_H
#define ALLOCATOR_H

#include <stddef.h>

/* A from-scratch heap allocator. The public surface mirrors libc so the
 * same test code could be pointed at the system malloc for comparison. */

void  *mm_malloc(size_t size);
void   mm_free(void *ptr);
void  *mm_realloc(void *ptr, size_t size);
void  *mm_calloc(size_t nmemb, size_t size);

/* Walks the whole heap and asserts every structural invariant (alignment,
 * matching header/footer, no two adjacent free blocks, free-list membership).
 * Returns 0 if consistent, nonzero on the first broken invariant. Tests call
 * this between operations; it is not meant for hot paths. */
int    mm_check(void);

/* Tear the heap down so a test can start from a known-empty state. */
void   mm_reset(void);

#endif
