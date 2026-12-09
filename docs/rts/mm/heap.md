---
layout: page
title: Hierarchical Heaps
parent: Memory Management
---

# Hierarchical Heaps

One of the key data structures in the MPL runtime system is the
**hierarchical heap**, which we often refer to simply as just a **heap**.
At any moment during execution there will be many heaps. Each heap is a
dynamically resizable memory region that contains [Heap Objects](object.html)
allocated during execution. Heaps do not overlap---every object is contained
within exactly one heap.

Heaps are organized in a tree structure which mirrors the fork-join task
structure of the program. This tree of heaps, called the **heap hierarchy**,
is a dynamic tree which grows and shrinks during execution, as tasks fork and
join.

Heaps are represented by the type [`HM_HierarchicalHeap`]({% src runtime/gc/hierarchical-heap.h "typedef struct HM_HierarchicalHeap {" %})
in `runtime/gc/hierarchical-heap.h`. A companion type,
[`HM_UnionFindNode`]({% src runtime/gc/hierarchical-heap.h "typedef struct HM_UnionFindNode {" %}), is used to accelerate [Heap Queries](heap-query.html)
and also keep track of old `HM_HierarchicalHeap` structs that can be
reclaimed.

## Depths

Every heap has a **depth**: its distance from the root of the hierarchy, the
same as the fork depth of the task that allocates in it. Depth 0 is the
**root heap**, which holds what the program allocates before the scheduler
starts. The scheduler runs the main program at depth 1, and each promoted fork
adds one: both the forking task and the new task continue at depth d + 1
(see [Scheduling](../sched)). A [Local Garbage Collection](lgc.html) never
reaches the root heap: it skips any pointer into it
([`forwardHHObjptr`]({% src runtime/gc/hierarchical-heap-collection.c "if (!isObjptr(op) || isObjptrInRootHeap(s, op))" %})).

## A thread's path

A thread does not see the whole tree. It holds a pointer to its **leaf**
heap, the field `hierarchicalHeap` of
[`GC_thread`]({% src runtime/gc/thread.h "typedef struct GC_thread {" %}), and
each heap points to the next heap above it through `nextAncestor`. This list
runs from the deepest heap to the shallowest, with strictly decreasing depths
([`assertInvariants`]({% src runtime/gc/hierarchical-heap.c "assert(thisDepth < lastDepth);" %})).
It holds only the heaps that the thread has allocated in, so it can skip
depths. The
[comment on `nextAncestor`]({% src runtime/gc/hierarchical-heap.h "The next non-empty ancestor heap" %})
calls this path copying: each thread has its own leaf-to-root path, and the
paths are merged only at joins.

A new heap is made by
[`HM_HH_new`]({% src runtime/gc/hierarchical-heap.c "HM_HierarchicalHeap HM_HH_new(GC_state s, uint32_t depth)" %}),
which takes the heap record and its union-find node from the run-time
system's fixed-size allocators.
[`HM_HH_extend`]({% src runtime/gc/hierarchical-heap.c "bool HM_HH_extend(GC_state s, GC_thread thread, size_t bytesRequested)" %})
adds a chunk for the thread to allocate in, first making a heap at the
thread's current depth if its leaf is shallower.
[`HM_HH_getHeapAtDepth`]({% src runtime/gc/hierarchical-heap.c "HM_HierarchicalHeap HM_HH_getHeapAtDepth(" %})
finds the heap at a given depth in the thread's path, and inserts a new one
if there is none.

## Fields

The fields of `HM_HierarchicalHeap`, in order:

* `ufNode`: the heap's union-find node. Chunks point to it through their
  `levelHead` field (see [Chunks](chunk.html) and [Heap Queries](heap-query.html)).
* `depth`: the heap's depth.
* `chunkList`: the [chunks](chunk.html) that hold the heap's objects.
* `subHeapForCC` and `subHeapCompletedCC`: chains of heaps at the same depth
  that were split off for a [Concurrent Garbage Collection](cgc.html), in
  progress and finished.
* `rememberedSet`: entries for down-pointers into this heap, from objects in
  shallower heaps, and for entangled objects (see
  [Entanglement Detection and Management](../em)).
* `concurrentPack`: the state of a concurrent collection of this heap.
* `entanglementSuspects`: the heap's list of entanglement suspects.
* `nextAncestor`: the next heap up the thread's path.
* `numDependants` and `heightDependants`: the size and height of the tree of
  union-find nodes merged into this one (see below).

## Joins

At a join with a task that another processor ran, the scheduler calls
[`GC_HH_joinIntoParent`]({% src runtime/gc/thread.c "void GC_HH_joinIntoParent(" %}),
which merges the child thread's path into the parent's with
[`HM_HH_merge`]({% src runtime/gc/hierarchical-heap.c "void HM_HH_merge(" %}).
[`HM_HH_zip`]({% src runtime/gc/hierarchical-heap.c "HM_HierarchicalHeap HM_HH_zip(" %})
walks the two paths together, by depth. Two heaps at the same depth become
one: the chunk lists, the remembered sets and the suspect lists are appended,
and the CC chains are linked. The appends relink the ends of the lists,
without walking them.

The child's heap record is not freed. Instead, its union-find node is linked
under the parent's
([`linkInto`]({% src runtime/gc/hierarchical-heap.c "HM_HH_getUFNode(right)->representative = HM_HH_getUFNode(left);" %})),
so the chunks that still point to it find the merged heap through a
[Heap Query](heap-query.html). Each representative keeps its **dependants**
(the nodes linked under it) in a tree, so that they can all be freed later by
[`HM_HH_freeAllDependants`]({% src runtime/gc/hierarchical-heap.c "void HM_HH_freeAllDependants(" %}),
for example at the end of a [Local Garbage Collection](lgc.html).

Then, at every join,
[`HM_HH_promoteChunks`]({% src runtime/gc/hierarchical-heap.c "void HM_HH_promoteChunks(" %})
moves the leaf up by one level, since after the join the task continues at
the depth it forked from. If the path has no heap at that depth, the leaf's
depth is just decremented. Otherwise the leaf is merged into that heap, in the same way as
above. When concurrent collections of the leaf are still in progress, the
merge is put off: the parent heap goes into the leaf's chain of finished
collections, and is merged in when they have all finished.

{: .note}
> **Not yet checked against the code:**
> * That nothing ever collects the root heap: only local collections were
>   checked, and no concurrent collection was seen to start at depth 0.
> * Which pointers between two heaps at the same depth get a remembered-set
>   entry.
> * That the dependants of a heap are always freed eventually (only some of
>   the callers of `HM_HH_freeAllDependants` were read).