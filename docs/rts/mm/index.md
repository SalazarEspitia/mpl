---
layout: page
title: Memory Management
parent: Runtime System
---

# Memory Management
{: .no_toc }

{: .review }
> This page is a first draft and may be incomplete or wrong in places. What
> hasn't been checked against the code yet is listed at the end of the page.

## Table of Contents
{: .no_toc .text-delta }
1. Table of Contents
{:toc}

The **memory manager** of MPL allocates the objects a program creates and
collects the ones it no longer needs. It is written in C, in the run-time
system, and works with the [scheduler](../sched): the shape of the heap
follows the shape of the parallel computation. The design is described in
the papers "Hierarchical Memory Management for Parallel Programs" and
"Provably Space-Efficient Parallel Functional Programming" (see
[Resources](../../resources.html#papers)).

## The heap hierarchy

Each task allocates in heaps of its own. When a task forks, both sides go
on one level deeper: the new side gets its heap at that depth at once
(`forceLeftHeap`). The forking side keeps its current chunk until it needs a
new one; that leftover of an old optimization has known problems, and
`forceLeftHeap` is the way to avoid it
([Hierarchical Heaps](heap.html#depths)). When they join, their
heaps are merged into the parent's. The heaps of all running tasks form a
tree, the **heap hierarchy**, which mirrors the tree of tasks
([Hierarchical Heaps](heap.html)).

When a task's objects are only ever seen by the task that allocated them
and by its descendants, the task can collect its own heaps without stopping
other tasks. When this is not so, the program is **entangled**, and the
run-time system has to know: see
[Entanglement Detection and Management](../em).

## Memory and objects

* [Block Allocator](block-allocator.html): gets memory from the operating
  system and hands it out in blocks, to each processor.
* [Chunks](chunk.html): a heap is a list of chunks, each made of one or
  more blocks. The chunk is the unit of memory that moves between heaps.
* [Heap Objects](object.html), [Object Headers](header.html) and the
  [Object Type Table](obj-type-table.html): the layout of objects, inherited
  from MLton, with header bits MPL adds for pinning, entanglement and
  marking.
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

Both use the remembered sets that the write barrier in the compiled code
fills (see [Entanglement Detection and Management](../em#barriers)), and
the write barrier also helps a concurrent collection keep track of
overwritten pointers. The [Read Barrier](read-barrier.html) pins entangled
objects, which a local collection then leaves in place.

## Support structures

A few other parts of `runtime/gc/` have no page of their own yet:

* **Remembered sets**
  ([`HM_remembered`]({% src runtime/gc/remembered-set.h "typedef struct HM_remembered {" %})):
  each heap records the down-pointers into it (from objects in shallower
  heaps, or from other heaps at the same depth), and the entangled objects
  it holds. A collection treats them as roots.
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
> * That remembered sets hold only the two kinds of entries named above
>   (both are made by the write barrier and `make_entangled`; other callers
>   were not checked).


Main source location: [`runtime/gc/`](https://github.com/MPLLang/mpl/tree/main/runtime/gc)
