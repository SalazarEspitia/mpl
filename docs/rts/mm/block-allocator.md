---
layout: page
title: Block Allocator
parent: Memory Management
---

# Block Allocator
{: .no_toc }

## Table of Contents
{: .no_toc .text-delta }
1. Table of Contents
{:toc}

The **block allocator** hands out the groups of contiguous blocks that
[Chunks](chunk.html) are made of. This page describes the code as of commit
`10112587c`. Its header comment says it is inspired by Hoard, the multithreaded allocator of Berger et al.
([`block-allocator.h`]({% src runtime/gc/block-allocator.h "/** Block allocator," "*/" %})).
Each processor has its own local allocator,
[`BlockAllocator`]({% src runtime/gc/block-allocator.h "typedef struct BlockAllocator {" "} *BlockAllocator;" %}),
and all processors share one
[`GlobalBlockAllocator`]({% src runtime/gc/block-allocator.h "typedef struct GlobalBlockAllocator {" "} *GlobalBlockAllocator;" %})
(`initLocalBlockAllocator`, called from
[`GC_lateInit`]({% src runtime/gc/init.c "initLocalBlockAllocator(s," %})
and [`GC_duplicate`]({% src runtime/gc/init.c "initLocalBlockAllocator(d," %})).

A request's **size class** c is the smallest c with 2<sup>c</sup> at least
the number of blocks requested
([`computeSizeClass`]({% src runtime/gc/block-allocator.c "static int computeSizeClass(size_t" "^}" %})).
Where the blocks come from depends on c and two run-time options,
`superblock-threshold` (default 7) and `megablock-threshold` (default 18)
([`allocateBlocksWithPurpose`]({% src runtime/gc/block-allocator.c "Blocks allocateBlocksWithPurpose(GC_state" "^}" %})).

## Superblocks

A request with c below `superblock-threshold` is served by the processor's
local allocator, from **superblocks**. A superblock is one block for its own
metadata,
[`SuperBlock`]({% src runtime/gc/block-allocator.h "typedef struct SuperBlock {" "} *SuperBlock;" %}),
followed by 2<sup>`superblock-threshold`</sup> blocks (128 by default)
([`mmapNewSuperBlocks`]({% src runtime/gc/block-allocator.c "static void mmapNewSuperBlocks(" "^}" %})).
A superblock serves one size class at a time, in groups of 2<sup>c</sup>
blocks, from its free list or from its unused space
([`allocateInSuperBlock`]({% src runtime/gc/block-allocator.c "static Blocks allocateInSuperBlock(" "^}" %})).
A completely empty superblock can switch to another size class.

The local allocator keeps its superblocks in lists, by size class and by
[fullness group]({% src runtime/gc/block-allocator.h "/** num groups" "};" %}):
`COMPLETELY_FULL`, `NEARLY_FULL`, `SOMEWHAT_FULL` and `NEARLY_EMPTY`. One more
list holds the `COMPLETELY_EMPTY` superblocks of all size classes.
[`fullness`]({% src runtime/gc/block-allocator.c "static enum FullnessGroup" "}" %})
picks the group from the number of free blocks and the run-time option
`emptiness-fraction` (f, default 0.25): a superblock with at least 1 − f of its
blocks free is `NEARLY_FULL`, one with less than f free is `NEARLY_EMPTY`, and
one in between is `SOMEWHAT_FULL`. To allocate, the allocator takes the
first superblock in the `NEARLY_FULL`, `SOMEWHAT_FULL` or `NEARLY_EMPTY` list
of the size class, in that order, and then a completely empty one
([`tryAllocateAndAdjustSuperBlocks`]({% src runtime/gc/block-allocator.c "static Blocks tryAllocateAndAdjustSuperBlocks(" "^}" %})).
If there is none, it maps new superblocks: enough to cover
`alloc-blocks-min-size` bytes (1024 blocks by default), or a single superblock
if that mapping fails.

Blocks freed by the processor that owns their superblock go straight back to
the superblock's free list. Blocks of another processor's superblock are
pushed, with a compare-and-swap, onto that processor's `firstFreedByOther`
list
([`freeBlocks`]({% src runtime/gc/block-allocator.c "if (owner ==" "memory_order_relaxed)) {}" %})).
The owner moves them into its own lists the next time it serves a request
from its superblocks
([`clearOutOtherFrees`]({% src runtime/gc/block-allocator.c "static void clearOutOtherFrees(GC_state" "^}" %})).

## Megablocks

A request with c at or above `superblock-threshold` is a **megablock**, and
goes to the global allocator. A new megablock has exactly the number of blocks
requested. A freed megablock whose size class is below
`megablock-threshold` is kept, in a list for its size class, under a mutex
([`freeMegaBlock`]({% src runtime/gc/block-allocator.c "static void freeMegaBlock(GC_state" "^}" %})).
A new request reuses a kept megablock of its own size class or the next one
up, if one is big enough
([`tryFindMegaBlock`]({% src runtime/gc/block-allocator.c "static MegaBlock tryFindMegaBlock(" "^}" %})).
Otherwise it maps a new one. A megablock of size class `megablock-threshold`
or more is never kept: freeing it unmaps it.

Those large megablocks are the only memory the block
allocator returns to the operating system. Superblocks and smaller megablocks
are kept for reuse.

`mmap` only guarantees page alignment. When the block size is larger than a
page,
[`mmapBlockAligned`]({% src runtime/gc/block-allocator.c "/* mmap only" "}" %})
maps a little extra and releases the excess, so that blocks stay aligned.

## Purposes and debugging

Each request names a **purpose**,
[`BlockPurpose`]({% src runtime/gc/block-allocator.h "enum BlockPurpose {" "};" %}),
such as `BLOCK_FOR_HEAP_CHUNK` or `BLOCK_FOR_REMEMBERED_SET`. The allocators
count the blocks allocated and freed for each purpose, and
[`logCurrentBlockUsage`]({% src runtime/gc/block-allocator.c "void logCurrentBlockUsage(" "^}" %})
logs those counts.

With the run-time option `debug-keep-free-blocks`, freed blocks are never
reused. Each one is stamped with a magic number and a pointer to a short
description of what freed it, kept at the end of the group's first block, to
help find accesses to freed memory in a debugger
([`block-allocator.h`]({% src runtime/gc/block-allocator.h "/** This is used" "*/" %}),
[`freeBlocks`]({% src runtime/gc/block-allocator.c "if (s->controls->debugKeepFreeBlocks)" "^}" %})).

## Run-time options

These options go between `@mpl` and `--` on a program's command line, as in
[Common Commands](../../common-cmds.html). They are parsed in
[`processAtMLton`]({% src runtime/gc/init.c "} else if ( (0 == strcmp(arg," "s->controls->megablockThreshold = xx;" %})
(`debug-keep-free-blocks`
[earlier in the same function]({% src runtime/gc/init.c '} else if (0 == strcmp (arg, "debug-keep-free-blocks"))' "s->controls->debugKeepFreeBlocks = TRUE;" %})).
[`GC_init`]({% src runtime/gc/init.c "s->controls->emptinessFraction = 0.25;" "s->controls->debugKeepFreeBlocks = FALSE;" %})
sets the defaults and
[checks the values]({% src runtime/gc/init.c "unless (isAligned(s->controls->blockSize," "s->controls->megablockThreshold);" %})
after parsing. `alloc-chunk` is also parsed and checked there, but nothing
reads its value.

| Option | Default | Meaning |
|---|---|---|
| `block-size` (or `min-chunk`) | the larger of the page size and 4096 bytes | The block size. A power of two, and a multiple of the page size. |
| `alloc-blocks-min-size` | 1024 blocks | How much memory to map at once for new superblocks (rounded up to whole superblocks). A positive multiple of the block size. |
| `superblock-threshold` | 7 | Size classes below it come from superblocks, which hold 2<sup>`superblock-threshold`</sup> blocks. At least 1, and at most `megablock-threshold`. |
| `megablock-threshold` | 18 | Megablocks of this size class or more are unmapped when freed. At least 1. |
| `emptiness-fraction` | 0.25 | Sets the bounds of the fullness groups. Strictly between 0 and 0.5. |
| `debug-keep-free-blocks` | off | Never reuse freed blocks (for debugging). |
