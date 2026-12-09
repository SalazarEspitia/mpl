---
layout: page
title: Memory Management
parent: Runtime System
---

# Memory Management

The **memory manager** of MPL allocates the objects a program creates and
collects the ones it no longer needs. It is written in C, in the run-time
system, and works with the [scheduler](../sched): the shape of the heap
follows the shape of the parallel computation. The design comes from the
papers "Hierarchical Memory Management for Parallel Programs" and "Provably
Space-Efficient Parallel Functional Programming" (see
[Resources](../../resources.html#papers)).

## The heap hierarchy

Each task allocates in heaps of its own. When a task forks, the two new
tasks get new heaps, one level deeper; when they join, their heaps are
merged into the parent's. The heaps of all running tasks form a tree, the
**heap hierarchy**, which mirrors the tree of tasks
([Hierarchical Heaps](heap.html)).

Most objects are only ever seen by the task that allocated them and by its
descendants. Such a task can collect its own heaps without stopping or
telling anyone. When this is not so, the program is **entangled**, and the
run-time system has to know: see
[Entanglement Detection and Management](../em).

## Memory and objects

* [Block Allocator](block-allocator.html): gets memory from the operating
  system and hands it out in blocks, to each processor.
* [Chunks](chunk.html): a heap is a list of chunks, each made of one or
  more blocks. The chunk is the unit of memory that moves between heaps.
* [Heap Objects](object.html), [Object Headers](header.html) and the
  [Object Type Table](obj-type-table.html): the layout of objects, inherited
  from MLton.
* [Forwarding Pointers](fwd-ptr.html): how a collection that moves an object
  leaves its new address behind.
* [Heap Queries](heap-query.html): how to find the heap that holds an
  object.
* [Call-Stacks](stack.html): each thread's stack, a heap object with a
  promotion stack for the scheduler.

## Collection

There are two collectors, each for a different part of the hierarchy:

* [Local Garbage Collection](lgc.html) collects the heaps of one task, deep
  in the hierarchy. It copies live objects, and keeps pinned objects where
  they are.
* [Concurrent Garbage Collection](cgc.html) collects a heap near the root,
  which many tasks may share. It marks without moving, while the program
  keeps running on other processors.

Both rely on barriers in the compiled code: the write barrier (see
[Entanglement Detection and Management](../em#barriers)) and the
[Read Barrier](read-barrier.html).

## Support structures

A few other parts of `runtime/gc/` have no page of their own yet:

* **Remembered sets**
  ([`HM_remembered`]({% src runtime/gc/remembered-set.h "typedef struct HM_remembered {" %})):
  each heap records the pointers into it from objects in shallower heaps,
  and the entangled objects it holds. A collection treats them as roots.
* **Epoch-based reclamation** (`ebr.c`): a chunk that other processors may
  still read, or a union-find node that they may still follow, is not freed
  at once. It is retired, and freed once every processor has passed a
  quiescent point
  ([`HM_EBR_retire`]({% src runtime/gc/entangled-ebr.h "void HM_EBR_retire(GC_state s, HM_chunk chunk);" %}),
  [`HH_EBR_retire`]({% src runtime/gc/hierarchical-heap-ebr.h "void HH_EBR_retire(GC_state s, HM_UnionFindNode hhuf);" %})).
* **Fixed-size allocators**
  ([`FixedSizeAllocator`]({% src runtime/gc/fixed-size-allocator.h "typedef struct FixedSizeAllocator {" %})):
  the records of heaps and their union-find nodes are allocated from these,
  one of each kind per processor.

{: .note}
> **Not yet checked against the code:**
> * That remembered sets hold exactly the two kinds of entries named above.


Main source location: [`runtime/gc/`](https://github.com/MPLLang/mpl/tree/main/runtime/gc)
