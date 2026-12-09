---
layout: page
title: Concurrent Garbage Collection
parent: Memory Management
---

# Concurrent Garbage Collection (CGC)

A [Local Garbage Collection](lgc.html) only reaches heaps deep in the
[hierarchy](heap.html), and it pauses the thread that owns them. The heaps
near the root, which hold data shared by many tasks, are collected instead by
**Concurrent Garbage Collection**, or **CGC**: a non-moving mark-and-sweep
collection of one heap, which runs on one processor while the program goes
on running on the others. The design comes from the paper "Provably
Space-Efficient Parallel Functional Programming" (see
[Resources](../../resources.html#papers)).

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
  space in a chunk,
  [`HM_HH_maybeRequestCC`]({% src runtime/gc/hierarchical-heap.c "void HM_HH_maybeRequestCC(GC_state s) {" %})
  checks the same policy with a larger threshold, and if it passes, raises
  the GC signal. The scheduler's signal handler then tries to start a
  collection, with `atPar = false`. This happens only at depths below
  `min-collection-depth`, where local collections don't run.

In both cases nothing happens if the thread is deeper than `max-cc-depth`.
The policy
([`checkPolicyforRoot`]({% src runtime/gc/hierarchical-heap.c "bool checkPolicyforRoot(" %}))
collects when the leaf heap holds at least `min-cc-size` bytes, and at least
a threshold ratio times what survived the heap's previous collections. The
ratio is `cc-par-threshold-ratio` at a promotion and `cc-seq-threshold-ratio`
otherwise. A heap may have several collections in progress at once, but no
more than `max-cc-chain-length`.

## Registering a collection

[`HM_HH_registerCont`]({% src runtime/gc/hierarchical-heap.c "objptr snapstack = copyStackOfThread(s, thread);" %})
takes a **snapshot** of the roots of the leaf heap: a few pointers the
scheduler passes in, and a copy of the thread's call-stack (and, in a signal
handler, of the interrupted thread's stack). It sets the heap's collection
state from `CC_UNREG` to `CC_REG`. Then
[`splitHeapForCC`]({% src runtime/gc/hierarchical-heap.c "void splitHeapForCC(GC_state s, GC_thread thread) {" %})
gives the thread a new, empty leaf heap at the same depth, whose
`subHeapForCC` field points to the heap being collected. The thread keeps
allocating in the new heap.

The interrupted thread is pushed onto the processor's deque, where any
processor may steal it and go on running it. The processor itself switches
to its scheduler thread, which does the collection
([`afterReturnToSched`]({% src basis-library/schedulers/spork/Scheduler.sml "fun afterReturnToSched () =" %})
calls
[`CC_collectAtRoot`]({% src runtime/gc/concurrent-collection.c "void CC_collectAtRoot(GC_state s, pointer threadp, pointer hhp) {" %})).

## The collection

The collector first claims the heap, moving its state from `CC_REG` to
`CC_COLLECTING` with a compare-and-swap
([`claimHeap`]({% src runtime/gc/concurrent-collection.c "bool claimHeap(HM_HierarchicalHeap heap) {" %})).
Then
[`CC_collectWithRoots`]({% src runtime/gc/concurrent-collection.c "void CC_collectWithRoots(" %}):

1. **Pinned objects.** Objects pinned in the heap are kept, and traced from
   ([`CC_filterPinned`]({% src runtime/gc/concurrent-collection.c "void CC_filterPinned(" %})).
1. **Marking.** From the snapshot roots, it marks every reachable object in
   the heap with bit 31 of its [header](header.html), and moves each chunk
   that holds a marked object from the heap's chunk list to a list of
   chunks to keep
   ([`markLoop`]({% src runtime/gc/concurrent-collection.c "void markLoop(GC_state s, ConcurrentCollectArgs* args) {" %})).
   Objects are never moved.
1. **Objects the mutator moved.** The mutator keeps running, so it may
   overwrite the only pointer to a live object. The write barrier catches
   this: when a store overwrites a pointer to an unmarked object in a heap
   under collection, the old value is pushed onto the heap's list of extra
   roots
   ([`HM_HH_addRootForCollector`]({% src runtime/gc/hierarchical-heap.c "void HM_HH_addRootForCollector(GC_state s, HM_HierarchicalHeap hh, pointer p) {" %})).
   The collector marks from these until it can close the list with nothing
   left in it.
1. **Unmarking.** Every object the collection marked is unmarked again, from
   a record kept as they were marked.
1. **Freeing.** Chunks that still have [entanglement suspect](../em)
   entries pointing into them are kept. Every other chunk with no marked
   object is freed. A chunk that holds a single live object is kept whole,
   with whatever dead objects it also holds.
1. The snapshot's stack copies are freed, and the state is set to
   `CC_DONE`.

The thread merges the collected heap back into its path the next time it
checks
([`mergeCompletedCCs`]({% src runtime/gc/hierarchical-heap.c "void mergeCompletedCCs(GC_state s, HM_HierarchicalHeap hh) {" %})),
when it registers another collection, at a join, or when it checks whether
to request one, once every collection in the chain is done. While a heap at some depth has a collection in progress,
local collections of the thread stop above that depth.

## Run-time options

| Option | Default | Meaning |
|---|---|---|
| `cc-par-threshold-ratio` (or `cc-threshold-ratio`) | 2.0 | Policy ratio at a promotion. More than 1.0. |
| `cc-seq-threshold-ratio` | 8.0 | Policy ratio between promotions. More than 1.0. |
| `min-cc-size` | 1m | Smallest leaf heap worth collecting. |
| `max-cc-chain-length` | 3 | Most collections in progress for one heap. At least 1. |
| `max-cc-depth` | 3 | Deepest heap a CGC may collect. |

With `collection-type none`, a CGC that starts returns without collecting.

{: .note}
> **Not yet checked against the code:**
> * That a CGC never runs at depth 0 (`CC_collectAtRoot` returns at depth 0,
>   but whether a heap at depth 0 can be registered was not checked).
> * Exactly which pointers the scheduler passes in as snapshot roots.
> * The order of the policy checks between the scheduler and
>   `HM_HH_registerCont`, beyond what is described above.
> * That a chunk with one live object keeps its dead objects (it follows
>   from freeing whole chunks; not traced through `saveChunk`).
> * That the scheduler thread's collection runs alongside the interrupted
>   thread whenever another processor steals it (the push is in the code;
>   the overlap was not observed).
