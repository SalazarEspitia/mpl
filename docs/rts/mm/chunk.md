---
layout: page
title: Chunks
parent: Memory Management
---

# Chunks
{: .no_toc }

## Table of Contents
{: .no_toc .text-delta }
1. Table of Contents
{:toc}

A **chunk** is a contiguous, block-aligned region of memory that holds
[Heap Objects](object.html) or other run-time data. Every [heap](heap.html) stores its objects in a
list of chunks. Each chunk begins with its metadata, the **chunk descriptor**,
which is the type
[`HM_chunk`]({% src runtime/gc/chunk.h "struct HM_chunk {" "} __attribute__((aligned(8)));" %})
in `runtime/gc/chunk.h`.

Chunks are made of **blocks**, which come from the run-time system's
[Block Allocator](block-allocator.html). This page describes the code as of
commit `10112587c`.

## Blocks, chunks and chunk lists

A **block** is a fixed-size, aligned piece of memory. The block size is set
once, at startup, with the run-time option `block-size` (or its other name,
`min-chunk`). The default is the larger of the system page size and 4096 bytes
([`init.c`]({% src runtime/gc/init.c "/* Not arbitrary;" "s->controls->allocBlocksMinSize = 1024 * s->controls->blockSize;" %})).
The block size must be a power of two and a multiple of the page size
([`init.c`]({% src runtime/gc/init.c "unless (isAligned(s->controls->blockSize," 'die ("block-size must be a power of two");' %})).

A chunk is one or more contiguous blocks, starting at a block boundary. The
comment on `HM_chunk` states the key invariant: every object in a chunk begins
within the chunk's
[first block]({% src runtime/gc/chunk.h "* A CRUCIAL INVARIANT" "* any arbitrary objptr by masking the pointer." %}).
So the descriptor of the chunk that holds an object is found by rounding the
object's address down to a multiple of the block size. This is what
[`HM_getChunkOf`]({% src runtime/gc/chunk.h "/* Find the associated" "}" %})
does, and it is the first step of a [Heap Query](heap-query.html). When an
allocation would cross a block boundary,
[`newObject`]({% src runtime/gc/new-object.c "/* If the allocation" "}" %})
starts a new chunk after it, so that no later object begins past the first
block.

After the descriptor comes an optional **start gap**, then the objects. The
objects end at the chunk's **frontier**; the space from the frontier to the
chunk's **limit** (its end) is free.
[`HM_getChunkStart`]({% src runtime/gc/chunk.c "pointer HM_getChunkStart(HM_chunk" "}" %})
gives the address just past the descriptor and the gap. The mutator allocates
by bumping its own frontier; the run-time system copies it into the chunk's
`frontier` field
([comment]({% src runtime/gc/chunk.h "/** These functions" "void HM_updateChunkFrontier(HM_chunk chunk, pointer frontier);" %})).
The figure shows a chunk of one block.

![Layout of a chunk]({{site.baseurl}}/assets/chunk-layout.png){:width="85%"}

Only the fixed-size allocator, which holds heap records and union-find nodes,
makes a start gap: it keeps a pointer to the allocator there, so that a freed
element can find its owner
([`fixed-size-allocator.c`](https://github.com/MPLLang/mpl/blob/10112587ce05b4c2d0eeee37ff002a373960927d/runtime/gc/fixed-size-allocator.c#L84-L96)).
[`HM_shiftChunkStart`]({% src runtime/gc/chunk.c "pointer HM_shiftChunkStart(HM_chunk" "}" %})
makes the gap: it must fit in one byte, ends on an 8-byte boundary, and can
only grow while the chunk holds no objects.

A chunk may hold many objects, but some objects get a chunk of their own.
For example:

* a sequence of at least half a block
  ([`GC_sequenceAllocate`]({% src runtime/gc/sequence-allocate.c "if (sequenceSizeAligned < s->controls->blockSize" "frontier = allocateLargeSequence(s, sequenceSizeAligned, ensureBytesFree);" %}),
  [`allocateLargeSequence`]({% src runtime/gc/sequence-allocate.c "if (!HM_HH_extend(s, thread, sequenceSizeAligned))" "newChunk->mightContainMultipleObjects = FALSE;" %}));
* the call-stack of a thread made by
  [`newThreadWithHeap`]({% src runtime/gc/new-object.c "HM_chunk sChunk" "sChunk->mightContainMultipleObjects = FALSE;" %});
* a call-stack that grows, in
  [`growStackCurrent`]({% src runtime/gc/garbage-collection.c "HM_chunk newChunk" "newChunk->levelHead = HM_HH_getUFNode(newhh);" %}).

Such a chunk has its `mightContainMultipleObjects` field set to false.

### Chunk lists

Chunks are linked into doubly linked **chunk lists** through the descriptor's
`nextChunk` and `prevChunk` fields. A list is an
[`HM_chunkList`]({% src runtime/gc/chunk.h "struct HM_chunkList {" "} __attribute__((aligned(8)));" %}),
with these fields, in order:

* `firstChunk` and `lastChunk` (`HM_chunk`): the two ends of the list.
* `usedSize` (`size_t`): the bytes in use in the list's chunks, from each
  chunk's start to its frontier.
* `size` (`size_t`): the total size of the list's chunks.

A comment notes that some chunk lists keep these two sizes up to date and
[others do not]({% src runtime/gc/chunk.c "/* SAM_NOTE:" "*/" %}).

Each heap,
[`HM_HierarchicalHeap`]({% src runtime/gc/hierarchical-heap.h "typedef struct HM_HierarchicalHeap {" "} *HM_HierarchicalHeap;" %}),
keeps its objects in the chunk list `chunkList`. Other run-time data is
stored in chunk lists too; for example, a heap's entanglement suspects are in
its `entanglementSuspects` list.
[`HM_appendChunkList`]({% src runtime/gc/chunk.c "void HM_appendChunkList(HM_chunkList" "^}" %})
joins one list onto the end of another by relinking the ends.

### Getting and freeing a chunk

[`HM_allocateChunk`](https://github.com/MPLLang/mpl/blob/10112587ce05b4c2d0eeee37ff002a373960927d/runtime/gc/chunk.c#L240-L266)
takes a size in bytes and appends a new chunk with at least that much free
space to a list. It adds the size of the descriptor, rounds up to whole
blocks, gets the blocks from the block allocator, and sets up the descriptor
([`HM_getFreeChunkWithPurpose`]({% src runtime/gc/chunk.c "HM_chunk HM_getFreeChunkWithPurpose(GC_state" "}" %}),
[`HM_initializeChunk`]({% src runtime/gc/chunk.c "HM_chunk HM_initializeChunk(pointer" "}" %})).
The block allocator may hand out more blocks than requested. The chunk's
`limit` still follows the rounded request, and its `numBlocks` field records
how many blocks the chunk owns.
[`HM_freeChunk`](https://github.com/MPLLang/mpl/blob/10112587ce05b4c2d0eeee37ff002a373960927d/runtime/gc/chunk.c#L180-L219)
returns all of them to the [Block Allocator](block-allocator.html).

To give a thread more room,
[`HM_HH_extend`]({% src runtime/gc/hierarchical-heap.c "bool HM_HH_extend(GC_state" "^}" %})
adds a new chunk to the thread's heap at its current depth (making that heap
if needed), sets the chunk's `levelHead` to the heap's union-find node, and
makes it the thread's current chunk.

## Chunk descriptor

`struct HM_chunk` has the fields below, in this order. The struct is 8-byte
aligned, and a
compile-time assertion checks that its size is
[a multiple of 8]({% src runtime/gc/chunk.h "COMPILE_TIME_ASSERT(HM_chunk__aligned," "(sizeof(struct HM_chunk) % 8) == 0);" %}).

* `levelHead` (`struct HM_UnionFindNode *`): the union-find node that leads
  to the heap holding the chunk.
  [`HM_getLevelHead`]({% src runtime/gc/chunk.c "HM_HierarchicalHeap HM_getLevelHead(HM_chunk" "^}" %})
  follows it to the heap (see [Heap Queries](heap-query.html)). It is `NULL` in
  a new chunk, and
  [`HM_unlinkChunk`](https://github.com/MPLLang/mpl/blob/10112587ce05b4c2d0eeee37ff002a373960927d/runtime/gc/chunk.c#L276-L315)
  clears it when it removes the chunk from a list.
* `frontier` (`pointer`): the end of the allocated objects.
* `limit` (`pointer`): the end of the chunk.
* `nextChunk` and `prevChunk` (`HM_chunk`): the neighbors in the chunk list.
* `startGap` (`uint8_t`): the size of the start gap, in bytes.
* `pinnedDuringCollection` (`bool`): used only during a
  [Local Garbage Collection](lgc.html), to mark which chunks hold pinned
  objects. It is always false
  [outside a collection]({% src runtime/gc/chunk.h "/* this bool" "bool pinnedDuringCollection;" %}).
* `retireChunk` (`bool`): set when a local collection moves an object out of
  the chunk while it processes remembered-set entries
  ([`hierarchical-heap-collection.c`](https://github.com/MPLLang/mpl/blob/10112587ce05b4c2d0eeee37ff002a373960927d/runtime/gc/hierarchical-heap-collection.c#L1296-L1302)),
  and on the last chunk of a concurrent list when another list is appended
  ([`concurrent-list.c`](https://github.com/MPLLang/mpl/blob/10112587ce05b4c2d0eeee37ff002a373960927d/runtime/gc/concurrent-list.c#L210-L214)).
  When a local collection frees a heap's chunks, it hands a chunk with this
  flag set to epoch-based reclamation (`HM_EBR_retire`)
  [instead of freeing it]({% src runtime/gc/hierarchical-heap-collection.c "HM_chunk chunk = level->firstChunk;" "HM_freeChunkWithInfo(s, chunk, &infoc, BLOCK_FOR_HEAP_CHUNK);" %}).
* `mightContainMultipleObjects` (`bool`): true in a new chunk; false in a
  chunk that holds a single large sequence or a call-stack.
* `tmpHeap` (`void*`): used by a
  [Concurrent Garbage Collection](cgc.html) to tell whether a chunk is in its
  [from-space or to-space](https://github.com/MPLLang/mpl/blob/10112587ce05b4c2d0eeee37ff002a373960927d/runtime/gc/concurrent-collection.c#L134-L140).
* `container` (`SuperBlock`) and `numBlocks` (`size_t`): where the chunk's
  blocks came from (a superblock, or `NULL` for a megablock; see below) and how
  many there are. Freeing the chunk uses both to give the blocks back.
* `decheckState` (`decheck_tid_t`): the id of the task that allocated in the
  chunk. [Entanglement Detection and Management](../em) compares it with the
  reading task's id
  ([`manage_entangled`](https://github.com/MPLLang/mpl/blob/10112587ce05b4c2d0eeee37ff002a373960927d/runtime/gc/decheck.c#L463-L470)).
  It is `DECHECK_BOGUS_TID` when the program is compiled with
  `-detect-entanglement false`.
* `magic` (`uint32_t`): set to
  [`CHUNK_MAGIC`]({% src runtime/gc/chunk.h "#define CHUNK_MAGIC" %})
  (`0xcafeface`) and checked by assertions. Freeing a chunk overwrites it with
  `0xfacefade`.
* `numSuspects` (`uint32_t`): the number of entanglement-suspect entries
  that point into the chunk. A concurrent collection keeps the chunk while it
  is nonzero
  ([comment]({% src runtime/gc/chunk.h "/* The number" "uint32_t numSuspects;" %}),
  [`concurrent-collection.c`]({% src runtime/gc/concurrent-collection.c "for (HM_chunk chunk = HM_getChunkListFirstChunk(origList);" "}" %})).
  It is not declared `_Atomic`, but the comment says it is accessed only
  atomically, and the counting functions use atomic built-ins
  ([`ES_countSuspect`](https://github.com/MPLLang/mpl/blob/10112587ce05b4c2d0eeee37ff002a373960927d/runtime/gc/entanglement-suspects.h#L16-L26)).
