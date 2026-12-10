---
layout: page
title: Concurrent Garbage Collection
parent: Memory Management
---

# Concurrent Garbage Collection (CGC)
{: .no_toc }

{: .review }
> This page is a first draft and may be incomplete or wrong in places. What
> hasn't been checked against the code yet is listed at the end of the page.

## Table of Contents
{: .no_toc .text-delta }
1. Table of Contents
{:toc}

A [Local Garbage Collection](lgc.html) only reaches heaps away from the root
of the [hierarchy](heap.html), and it pauses the thread that owns them. The
heaps near the root, which hold data shared by many tasks, are collected by
**Concurrent Garbage Collection**, or **CGC**: a non-moving mark-and-sweep
collection of one heap, which runs on one processor while the program goes
on running on the others. With the default options the two overlap: local
collections start at depth 2, and a CGC may collect a heap down to depth 3.
The design is described in the paper "Provably Space-Efficient Parallel
Functional Programming" (see [Resources](../../resources.html#papers)).

The code is in `runtime/gc/concurrent-collection.c`, with the policy and the
bookkeeping in `runtime/gc/hierarchical-heap.c`.

## When it runs

A CGC collects a thread's leaf heap, and is started by the scheduler in one
of two ways:

* **At a promotion.** Before a spork is promoted, the scheduler tries to
  start a collection of the forking thread's heap
  ([`trySpawnGC`]({% src basis-library/schedulers/spork/Scheduler.sml "fun trySpawnGC {atPar: bool} (interruptedThread: Thread.t) : bool =" %}),
  with `atPar = true`).
* **During long sequential stretches.** Whenever the mutator runs out of
  space in a chunk, or polls for a signal,
  [`HM_HH_maybeRequestCC`]({% src runtime/gc/hierarchical-heap.c "void HM_HH_maybeRequestCC(GC_state s) {" %})
  checks the same policy with a larger threshold, and if it passes, raises
  the GC signal. The scheduler's signal handler then tries to start a
  collection, with `atPar = false`. This happens only at depths less than
  `min-collection-depth` (shallower than where local collections run).

In both cases the scheduler gives up at once if the thread is deeper than
`max-cc-depth`, or if a collection it started is still waiting for the
scheduler thread. Otherwise
[`HM_HH_registerCont`]({% src runtime/gc/hierarchical-heap.c "Bool HM_HH_registerCont(" %})
first merges the heap's finished collections back, then checks the policy
([`checkPolicyforRoot`]({% src runtime/gc/hierarchical-heap.c "bool checkPolicyforRoot(" %})),
which collects when the leaf heap holds at least `min-cc-size` bytes, and at
least a threshold ratio times what survived the heap's previous collections.
A collection still in progress counts as if everything in it survived. The
ratio is `cc-par-threshold-ratio` at a promotion and `cc-seq-threshold-ratio`
otherwise, so a request raised by `HM_HH_maybeRequestCC` is checked again
there. A heap may have several collections in progress at once, but no more
than `max-cc-chain-length`.

## Registering a collection

When the policy passes, `HM_HH_registerCont` takes a **snapshot** of the
roots of the leaf heap
([`copyStackOfThread`]({% src runtime/gc/hierarchical-heap.c "objptr snapstack = copyStackOfThread(s, thread);" %})):

* three `ref` cells the scheduler passes in, kept as `snapLeft`,
  `snapRight` and `snapTemp`. The first two hold `NONE`; the third holds
  the collection's task data (the interrupted thread and the heap to
  collect), which keeps them alive through the collection
  ([`trySpawnGC`]({% src basis-library/schedulers/spork/Scheduler.sml "val cont_arr3 = ref gcTaskData" %}));
* a copy of the thread's call-stack;
* in a signal handler, a copy of the interrupted thread's stack.

It sets the heap's collection state from `CC_UNREG` to `CC_REG`. Then
[`splitHeapForCC`]({% src runtime/gc/hierarchical-heap.c "void splitHeapForCC(GC_state s, GC_thread thread) {" %})
gives the thread a new, empty leaf heap at the same depth, whose
`subHeapForCC` field points to the heap being collected. The thread keeps
allocating in the new heap.

The processor then switches to its scheduler thread
([`afterReturnToSched`]({% src basis-library/schedulers/spork/Scheduler.sml "fun afterReturnToSched () =" %})).
That pushes the interrupted thread onto the processor's deque, where any
processor may steal it and go on running it, and does the collection
([`CC_collectAtRoot`]({% src runtime/gc/concurrent-collection.c "void CC_collectAtRoot(GC_state s, pointer threadp, pointer hhp) {" %})).
When the collection is over, it pops the thread back and resumes it, if no
one stole it in the meantime.

## The collection

The collector first claims the heap, moving its state from `CC_REG` to
`CC_COLLECTING` with a compare-and-swap
([`claimHeap`]({% src runtime/gc/concurrent-collection.c "bool claimHeap(HM_HierarchicalHeap heap) {" %})).
Then
[`CC_collectWithRoots`]({% src runtime/gc/concurrent-collection.c "void CC_collectWithRoots(" %}):

1. **Remembered set.**
   [`CC_filterPinned`]({% src runtime/gc/concurrent-collection.c "void CC_filterPinned(" %})
   drops the heap's remembered-set entries that are no longer needed (a
   down-pointer whose source is in this heap, or an entangled object whose
   unpin depth is at least the heap's depth). The collector then marks from
   each remaining entry's object and its source
   ([`forwardPinned`]({% src runtime/gc/concurrent-collection.c "void forwardPinned(GC_state s, HM_remembered remElem, void* rawArgs) {" %})).
1. **Marking.** From the snapshot roots, it marks every reachable object in
   the heap with bit 31 of its [header](header.html), and moves each chunk
   that holds a marked object from the heap's chunk list to a list of
   chunks to keep
   ([`markLoop`]({% src runtime/gc/concurrent-collection.c "void markLoop(GC_state s, ConcurrentCollectArgs* args) {" %})).
   Objects are never moved.
1. **Pointers the mutator overwrites.** The mutator keeps running, so it
   may overwrite the only pointer to a live object. The write barrier
   catches this: when a store overwrites a pointer to an unmarked object in
   a heap at the same depth whose collection is registered (its state is not
   `CC_UNREG`), the old value is pushed onto that heap's list of extra
   roots
   ([`HM_HH_addRootForCollector`]({% src runtime/gc/hierarchical-heap.c "void HM_HH_addRootForCollector(GC_state s, HM_HierarchicalHeap hh, pointer p) {" %})).
   The collector marks from these until it can close the list with nothing
   left in it.
1. **Unmarking.** Every object the collection marked is unmarked again, from
   a record kept as they were marked.
1. **Freeing.** Chunks that still have [entanglement suspect](../em)
   entries pointing into them are kept. Every other chunk with no marked
   object is freed. A chunk is kept or freed whole, and nothing is
   compacted, so a chunk that holds a single live object keeps whatever dead
   objects it also holds
   ([`saveChunk`]({% src runtime/gc/concurrent-collection.c "void saveChunk(HM_chunk chunk, ConcurrentCollectArgs* args) {" %})).
1. The snapshot's stack copies are freed, and the state is set to
   `CC_DONE`.

The thread merges the collected heap back into its path the next time it
checks
([`mergeCompletedCCs`]({% src runtime/gc/hierarchical-heap.c "void mergeCompletedCCs(GC_state s, HM_HierarchicalHeap hh) {" %})),
when it registers another collection, at a join, or when it checks whether
to request one, once every collection in the chain is done. While a heap has
collections registered and not yet merged back, local collections of the
thread only collect heaps deeper than it.

## Run-time options

| Option | Default | Meaning |
|---|---|---|
| `cc-par-threshold-ratio` (or `cc-threshold-ratio`) | 2.0 | Policy ratio at a promotion. More than 1.0. |
| `cc-seq-threshold-ratio` | 8.0 | Policy ratio between promotions. More than 1.0. |
| `min-cc-size` | 1m | Smallest leaf heap worth collecting. |
| `max-cc-chain-length` | 3 | Most collections in progress for one heap. At least 1. |
| `max-cc-depth` | 3 | Deepest heap a CGC may collect. |

With `collection-type none`, `CC_collectAtRoot` returns at once.

{: .note}
> **Not yet checked against the code:**
> * That a CGC never runs at depth 0 (`CC_collectAtRoot` returns at depth 0,
>   but whether a heap at depth 0 can be registered was not checked).
> * That a collection runs alongside the interrupted thread when another
>   processor steals it (the push and the steal are in the code; the overlap
>   was not observed).
