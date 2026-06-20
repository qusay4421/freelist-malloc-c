# freelist-malloc-c

A from-scratch heap allocator in C: `mm_malloc`, `mm_free`, `mm_realloc`, and
`mm_calloc`, built on an explicit free list with boundary-tag coalescing. It is
the classic "build your own malloc" exercise, written to actually hold up under
a few million randomized operations rather than just pass a demo.

## Why

`malloc` is one of those things you use constantly and rarely look inside. This
implements the real mechanics: how a block knows its own size, how the allocator
finds the block physically before it without scanning, how freeing two
neighbours merges them back into one, and how every one of those steps can be
checked for correctness.

## How it works

Each block carries an 8-byte **header** and an 8-byte **footer**, both holding
`size | allocated-bit`. The duplicated footer is the interesting part: to
coalesce with the block that physically precedes us, we read the footer sitting
just below our header. That tells us the previous block's size, so we can step
back to its start in O(1) without ever scanning the heap. This is the boundary-tag
trick from Knuth.

Free blocks reuse their now-idle payload to store two pointers, threading
themselves onto a doubly linked **explicit free list**. Allocation is first-fit
over that list; `mm_free` flips the allocated bit, merges with free physical
neighbours (four cases: neither, prev, next, both), and pushes the merged block
back on the list head.

The heap is a single large `mmap` virtual reservation with a hand-rolled "brk"
pointer. Keeping the address space contiguous is what makes the boundary-tag
pointer arithmetic always valid. Pages are only committed when touched, so the
1 GB reservation costs nothing until used. A prologue/epilogue block pair frames
the heap so the coalescing logic never has to special-case the edges.

`mm_realloc` shrinks in place (splitting off the tail), grows in place when the
next block is free and the pair is large enough (avoiding a copy on the common
grow-an-array pattern), and otherwise falls back to allocate-copy-free.

### The heap checker

`mm_check()` walks the entire heap and asserts the structural invariants:
every block is 16-byte aligned, each header equals its footer, no two adjacent
free blocks survive a coalesce, and the number of free blocks found by walking
memory equals the number on the free list. The tests call it between operations,
so corruption is caught at the step that caused it, not three thousand
operations later.

## Run the tests

```sh
make test
```

The suite covers alignment for every size 1..512, a no-overlap test that tags
every byte of 200 live blocks and re-reads them, all four coalesce cases,
realloc grow/shrink/free-on-zero with data preserved, calloc zeroing and
overflow rejection, and a 40,000-operation randomized stress test that keeps a
per-block fingerprint and verifies it survives every malloc/free/realloc. The
run does ~3.1 million assertions.

```sh
# also clean under sanitizers
gcc -std=c11 -g -fsanitize=address,undefined -Wall -Wextra -Wpedantic \
    -o test_san allocator.c test.c && ./test_san
```

Builds clean under `-Wall -Wextra -Wpedantic`.

## Notes / next steps

- First-fit keeps the code readable; a segregated free list (size-class bins)
  would cut allocation from O(free blocks) toward O(1) and reduce fragmentation.
- Not thread-safe by design. A real allocator would add per-arena locking or
  per-thread caches.
- No `mmap`-per-large-object path; everything comes from the one reservation.
