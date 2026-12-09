---
layout: page
title: Local Garbage Collection
parent: Memory Management
---

# Local Garbage Collection (LGC)

In the [Heap Hierarchy](heap.html), leaf heaps (and nearby ancestors, generally
deep in the hierarchy) are subjected to a hybrid copying/in-place collection
algorithm called **Local Garbage Collection**, or **LGC** for short.
The algorithm is hybrid in the sense that certain "pinned" objects are kept
in-place but all other live objects are forwarded (copied) into fresh heaps.
The forwarding component of the algorithm is an adaptation of
[Cheney's classic algorithm](https://en.wikipedia.org/wiki/Cheney%27s_algorithm).

An LGC runs on the processor of the thread whose heaps it collects, inside a
call that thread makes into the run-time system. The code is
[`HM_HHC_collectLocal`]({% src runtime/gc/hierarchical-heap-collection.c "void HM_HHC_collectLocal(GC_state s, uint32_t desiredScope)" %})
in `runtime/gc/hierarchical-heap-collection.c`.

## When it runs

When the mutator runs out of space in its current [chunk](chunk.html), it
calls the run-time system, which calls
[`HM_ensureHierarchicalHeapAssurances`]({% src runtime/gc/local-heap.c "void HM_ensureHierarchicalHeapAssurances(" %}).
That function asks
[`HM_HH_desiredCollectionScope`]({% src runtime/gc/hierarchical-heap.c "uint32_t HM_HH_desiredCollectionScope(GC_state s, GC_thread thread)" %})
for the shallowest depth worth collecting, and collects if that depth is at
most the thread's current depth. The policy is:

* No collection before the scheduler has registered its deques.
* No collection until the thread has allocated, since its last collection,
  at least `collection-threshold-ratio` times what survived that collection.
* Starting from the leaf, add heaps up the thread's path while their total
  size stays under a budget of four times the bytes allocated since the last
  collection, and not above the depth of the oldest task in the processor's
  deque (see below). If the total is under `min-collection-size`, don't
  collect.
* Then walk up again from the leaf, stopping before the total would reach
  three quarters of that amount, so that mostly empty shallow heaps are left
  out. The depth reached is the desired scope.

## Scope

The collection's scope is a range of depths, from `minDepth` to the thread's
current depth. Each processor's deque holds the tasks it has promoted, at the
index of the depth they were forked at, and its bottom index is the current
depth of the thread it runs. Before collecting, the processor pops entries
off the bottom of its own deque
([`tryClaimLocalScope`]({% src runtime/gc/local-scope.c "bool tryClaimLocalScope(GC_state s) {" %})),
one depth at a time, so that no other processor can steal those tasks while
the collection runs. It stops at the shallowest depth allowed, the largest
of:

* the desired scope;
* the thread's `minLocalCollectionDepth`, which starts at
  `min-collection-depth` (1 for the scheduler's own threads);
* the depth just below any heap with a concurrent collection in progress
  ([`minDepthWithoutCC`]({% src runtime/gc/hierarchical-heap-collection.c "uint32_t minDepthWithoutCC(GC_thread thread)" %})),
  so that an LGC and a [CGC](cgc.html) never work on the same heap.

At the end,
[`releaseLocalScope`]({% src runtime/gc/local-scope.c "void releaseLocalScope(" %})
puts the deque's bottom back where it was. With `collection-type superlocal`,
only the leaf's depth is collected.

## Steps

Objects are copied into a new **to-space** heap at their own depth: an LGC
never changes an object's depth.

1. **Remembered sets.** For each heap in scope,
   [`tryUnpinOrKeepPinned`]({% src runtime/gc/hierarchical-heap-collection.c "void tryUnpinOrKeepPinned(GC_state s, HM_remembered remElem, void *rawArgs)" %})
   goes through its remembered set. An entry whose object is no longer
   pinned is dropped. An object is unpinned if its depth is now no deeper
   than its unpin depth
   ([`tryUnpinWithDepth`]({% src runtime/gc/pin.c "bool tryUnpinWithDepth(objptr op, uint32_t opDepth) {" %})).
   Entries still needed are kept, in the to-space's remembered set, and the
   pinned object is traced from in place
   ([`LGC_markAndScan`]({% src runtime/gc/hierarchical-heap-collection.c "LGC_markAndScan(s, remElem, rawArgs);" %})):
   its chunk is moved to a list of pinned chunks for its depth, and marked
   with `pinnedDuringCollection`. Other processors may be reading these
   objects, so in this step forwarding pointers are installed with a
   compare-and-swap.
1. **Roots.** The collection forwards the pointers in the current stack and
   thread, in threads saved by the run-time system (during a signal handler,
   or while a new thread is made), and in the part of the deque that is in
   scope.
1. **Copying.** For each depth, from the deepest up, the collection forwards
   the `from` objects of the to-space's remembered-set entries, then scans
   the to-space objects in order, Cheney style, forwarding each pointer they
   hold
   ([`forwardHHObjptr`]({% src runtime/gc/hierarchical-heap-collection.c "void forwardHHObjptr(" %})).
   A pointer out of scope is left alone, and so is a truly pinned object. A
   chunk that holds a single large object is moved to the to-space whole,
   instead of copying the object
   ([`relocateObject`]({% src runtime/gc/hierarchical-heap-collection.c "This chunk contains *only* this object" %})).
1. **Suspects.** The heaps' [entanglement suspect](../em) lists are rebuilt:
   each entry follows its object's forwarding pointer, and entries for dead
   objects are dropped
   ([`ES_foreachSuspect`]({% src runtime/gc/hierarchical-heap-collection.c "ES_foreachSuspect(s, suspects, &fObjptrClosure);" %})).
1. **Freeing.** The from-space chunks are freed, except those flagged
   `retireChunk`, which other processors may still be reading: they go to
   epoch-based reclamation
   ([`HM_EBR_retire`]({% src runtime/gc/hierarchical-heap-collection.c "HM_EBR_retire(s, chunk);" %})).
   The union-find dependants of each from-space heap are retired the same
   way.
1. **Pinned chunks** go back into their old heap records, and the to-space
   heaps are [zipped](heap.html#joins) with them into the thread's new path
   ([`HM_HH_zip`]({% src runtime/gc/hierarchical-heap-collection.c "hh = HM_HH_zip(s, hh, hhToSpace);" %})).

Finally the thread records the bytes that survived, which the policy above
uses for the next collection.

## Run-time options

These go between `@mpl` and `--` on a program's command line (see
[`init.c`]({% src runtime/gc/init.c 'else if (0 == strcmp (arg, "collection-type")) {' %})).
Sizes take a suffix `k`, `m` or `g`.

| Option | Default | Meaning |
|---|---|---|
| `collection-type` | `local` | `none` turns local collections off, and makes concurrent collections return without collecting; `superlocal` collects only the leaf's depth. |
| `collection-threshold-ratio` | 8.0 | Allocation, as a multiple of what survived the last collection, before the next one. At least 1.0. |
| `min-collection-size` | 1m | The smallest amount of data to collect. |
| `min-collection-depth` | 2 | The shallowest depth a thread's LGC may claim. More than 0. |

{: .note}
> **Not yet checked against the code:**
> * That the purpose of popping the deque is to keep thieves away from the
>   heaps in scope (the code does it; the reason is inferred).
> * That an LGC and a CGC never touch the same heap at once, beyond what
>   `minDepthWithoutCC` shows.
> * That the compare-and-swap in step 1 is needed because of concurrent
>   readers of entangled objects (inferred from the code's comments).
> * That a chunk with `retireChunk` set may still be read by other
>   processors.