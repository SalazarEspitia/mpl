---
layout: page
title: Entanglement Detection and Management
parent: Runtime System
---

# Entanglement Detection and Management
{: .no_toc }

## Table of Contents
{: .no_toc .text-delta }
1. Table of Contents
{:toc}

A task is **entangled** when it gets hold of an object allocated by a
concurrent task: one that is neither its ancestor nor a task that has already
joined with it. A program in which this never happens is **disentangled**.
The [heap hierarchy](../mm/heap.html) is built on this property: a task
normally only reads objects in its own heaps and its ancestors' heaps, and a
[Local Garbage Collection](../mm/lgc.html) moves objects in a task's heaps
without telling anyone else.

Entanglement can only arise through mutable state, for example when one task
writes an object into a `ref` and a concurrent task reads it. MPL does not
reject such programs. It detects entanglement when it happens, and
**manages** it: the objects involved are pinned, so that no collection moves
them while other tasks may hold pointers to them. The ideas come from the
papers "Disentanglement in Nested-Parallel Programs", "Entanglement Detection
with Near-Zero Cost" and "Efficient Parallel Functional Programming with
Effects" (see [Resources](../../resources.html#papers)).

Detection is on by default. Compiling with `-detect-entanglement false`
leaves out the read barrier and links the run-time system built without
`DETECT_ENTANGLEMENT`, where the checks below always succeed.

## Task identities

Each thread carries the identity of the task it runs, `decheckState`, of
type
[`decheck_tid_t`]({% src runtime/gc/decheck.h "typedef union {" %}).
Each [chunk](../mm/chunk.html) records the identity of the task that
allocated in it, in its own `decheckState` field. An identity is the task's
position in the fork tree:

* a **path**, with one bit per fork on the way from the root (set for a right
  child), and
* a **tree depth** (the number of forks) and a **DAG depth** (the number of
  forks and joins), packed into one word.

A fork gives the two new tasks the parent's path extended by one bit, and a
join gives the continuing task the parent's path back, with a DAG depth one
more than the larger of the two sides
([`GC_HH_decheckJoin`]({% src runtime/gc/decheck.c "tid.internal.path = t1.internal.path | (1 << td);" %})).
Each thread also keeps `decheckSyncDepths`: for each tree depth, the DAG
depth of its identity when it was last at that tree depth, updated at every
fork and join. The fork depth is limited to
[31]({% src runtime/gc/decheck.c "#define MAX_FORK_DEPTH 31" %}),
so the scheduler stops promoting at that depth when detection is on.

[`decheck`]({% src runtime/gc/decheck.c "bool decheck(GC_state s, objptr ptr) {" %})
asks whether an object is safe for the current task: whether the task that
allocated it is ordered before the current one. That is true if the two
paths are equal, if the allocator is an ancestor of the current task, or if
the allocator's DAG depth is at most the current task's sync depth at their
lowest common ancestor, meaning that the allocator has joined back since
([`decheckIsOrdered`]({% src runtime/gc/decheck.c "return p1 == lca_path || dag_depth(t1) <= decheckGetSyncDepth(thread, llen);" %})).

## Barriers

The compiler calls into the run-time system on some reads and writes of
mutable fields that hold pointers.

The **write barrier**,
[`Assignable_writeBarrier`]({% src runtime/gc/assign.c "void Assignable_writeBarrier(" %}),
runs when a pointer `src` is stored into an object `dst`. If the two are in
different heaps and both pass `decheck`, it looks at their depths. Unless
`dst` is deeper than `src` (an up-pointer, which needs nothing), the store
makes a **down-pointer**: `src` is pinned with pin type `PIN_DOWN` and unpin
depth the depth of `dst`
([`pinObject`]({% src runtime/gc/assign.c "bool success = pinObject(s, src, unpinDepth, PIN_DOWN);" %})),
the pair is recorded in a remembered set, that of the heap at `src`'s depth
in the current thread's path, and `dst` becomes an entanglement suspect.
(Heaps split off for a concurrent collection are a special case at equal
depths.) If `src` passes `decheck` but `dst` does not, then
`src` is being made visible to a concurrent task, and it is managed as below
([`manage_entangled`]({% src runtime/gc/assign.c "newsrc = manage_entangled (s, src, HM_getChunkOf(dstp)->decheckState);" %})).
The write barrier also helps
[Concurrent Garbage Collection](../mm/cgc.html), see that page.

The **read barrier** checks the pointer read out of a suspect. It is
described on its own page, [Read Barrier](../mm/read-barrier.html). A
compare-and-swap on an array of pointers checks the old value it returns in
the same way
([`ArrayP_cas`]({% src include/c-chunk.h "Objptr ArrayP_cas(CPointer s, Objptr a, Word64 i, Objptr x, Objptr y) {" %})).

## Entanglement suspects

An **entanglement suspect** is a mutable object through which a task might
read an entangled pointer. Bit 30 of its [header](../mm/header.html) is set
([`SUSPECT_MASK`]({% src runtime/gc/entanglement-suspects.h "#define SUSPECT_MASK ((GC_header)0x40000000)" %})),
and the object is listed in the `entanglementSuspects` list of a heap
([`ES_add`]({% src runtime/gc/entanglement-suspects.c "void ES_add(GC_state s, HM_chunkList es, objptr op)" %})).
The read barrier only does real work on suspects, so for most reads it costs
one test of a header bit.

At a join, the scheduler clears the suspects of the heap at the depth the task
continues at
([`clear_suspect`]({% src runtime/gc/entanglement-suspects.c "void clear_suspect(" %})).
An object pinned with `PIN_ANY` whose unpin depth is shallower than that heap
stays a suspect, and its entry moves to the heap at its unpin depth. For the
others, the suspect bit is cleared. Each chunk counts the suspect entries
that point into it (`numSuspects`), so that a
[concurrent collection](../mm/cgc.html) does not free a chunk while an entry
still points there.

## Managing an entangled object

[`manage_entangled`]({% src runtime/gc/decheck.c "uint32_t unpinDepth = lcaHeapDepth(reader, allocator);" %})
takes the object and the identity of the task that is about to see it. The
**unpin depth** is the depth of the heap of the two tasks' lowest common
ancestor ([`lcaHeapDepth`]({% src runtime/gc/decheck.c "int lcaHeapDepth(decheck_tid_t t1, decheck_tid_t t2)" %})).
[`make_entangled`]({% src runtime/gc/decheck.c "void make_entangled(" %})
then pins the object with pin type `PIN_ANY` and that unpin depth. If the
object is immutable, everything reachable from it is pinned too, since the
reader can follow those pointers without any barrier. If it is mutable, it
becomes a suspect, listed in the heap at the unpin depth. When the object
itself (not one reachable from it) changes pin type, an entry with no `from`
object is added to the remembered set of its heap.

Pinning is done by
[`pinObjectInfo`]({% src runtime/gc/pin.c "objptr pinObjectInfo(" %}),
with a compare-and-swap on the header. If the object is already pinned, its
unpin depth only goes down: it becomes the smaller of the old and the new.
The pin type and unpin depth are kept in bits 20 to 29 of the header
([`pin.h`]({% src runtime/gc/pin.h "#define PIN_MASK ((GC_header)0x30000000)" %})).

A pinned object stays where it is during a
[Local Garbage Collection](../mm/lgc.html). As tasks join, heaps move up the
hierarchy, and once the object's heap is no deeper than its unpin depth, an
LGC unpins it: no concurrent task can still hold a pointer it does not
share.

{: .note}
> **Not yet checked against the code:**
> * That entanglement can only arise through mutable state, and the
>   definitions of entangled and disentangled in the first paragraphs (from
>   the papers).
> * That unpinning at the unpin depth is safe because no concurrent task can
>   still see the object (the reason is inferred).
> * That the read barrier costs one header test for non-suspects in every
>   code generator (checked only in the translation to RSSA).
> * That immutable objects are pinned transitively because reads of their
>   fields have no barrier (the reason is inferred).
> * The exact conditions under which `make_entangled` adds a remembered-set
>   entry (summarized above, not traced through every case).
> * Why suspects are cleared at joins (the code does it; the reason was not
>   checked).
