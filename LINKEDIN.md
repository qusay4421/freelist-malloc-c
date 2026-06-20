I wrote my own malloc in C this weekend to actually understand what happens under the hood.

It's an explicit free list with boundary-tag coalescing: every block stores its size in both a header and a footer, and that duplicated footer is what lets the allocator merge a freed block with its left neighbour in O(1) without scanning. There's a heap checker that walks every block and asserts the invariants, so the randomized stress test (40k ops, ~3.1M assertions) catches corruption at the exact step that caused it. Clean under -Wall -Wextra -Wpedantic and ASan/UBSan.

https://github.com/qusay4421/freelist-malloc-c
