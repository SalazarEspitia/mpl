---
layout: page
title: Read Barrier
parent: Memory Management
---

# Read Barrier

The **read barrier** is the code that runs when a program reads a pointer
out of a mutable object: a `ref` or an array. It is how MPL detects that a
task is about to see an object allocated by a concurrent task, that is, how
it detects **entanglement** (see
[Entanglement Detection and Management](../em)). The ideas behind it are in
the paper "Entanglement Detection with Near-Zero Cost" (see
[Resources](../../resources.html#papers)).

Most reads need no work, so the barrier has a fast path in the compiled code
and a slow path in the run-time system.

## Which reads have a barrier

The primitives `Ref_deref` and `Array_sub` carry a flag `readBarrier`, which
is true for the versions the Basis Library uses. In the SSA2 intermediate
language a read becomes a `Select` with that flag. The basis also has
variants without the barrier, `Ref_deref_noReadBarrier` and
`Array_sub_noReadBarrier`, which the scheduler uses through
`MLton.HM.refDerefNoBarrier` and `MLton.HM.arraySubNoBarrier`.

The barrier is emitted only when entanglement detection is on and the value
read is a pointer. Detection is on by default; the compiler option
`-detect-entanglement false` turns it off, and the program is then linked
with a run-time system built without `DETECT_ENTANGLEMENT`.

## The fast path

The compiler emits the barrier when it translates SSA2 to RSSA
([`ssa2-to-rssa.fun`]({% src mlton/backend/ssa2-to-rssa.fun "(* optimistically perform the read first *)" %})).
For each such read it generates:

1. the read itself, done optimistically;
1. a test of bit 30 (`0x40000000`) in the [header](header.html) of the
   object read from: the **suspect** bit;
1. if the bit is clear, a jump to the rest of the code with the value read;
1. if it is set, a call to the run-time system, whose result replaces the
   value read.

So a read from an object that is not an entanglement suspect costs one load
of its header, a mask and a branch. In the C code the call goes through
[`GC_readBarrier`]({% src include/c-chunk.h "static inline Objptr GC_readBarrier(CPointer s, Objptr obj, CPointer field) {" %}).

## The slow path

[`Assignable_readBarrier`]({% src runtime/gc/assign.c "if (!isObjptr(ptr) || HM_HH_getDepth(objHH) == 0 || !ES_contains(NULL, obj))" %})
in `runtime/gc/assign.c` reads the field again, with acquire ordering. It
returns the value as it is if:

* the value is not a pointer,
* the object read from is in the root heap (depth 0), or
* the object is not a suspect after all.

Otherwise it asks
[`decheck`]({% src runtime/gc/decheck.c "bool decheck(GC_state s, objptr ptr) {" %})
whether the task that allocated the value is ordered before the current
task. If it is, the read is safe. If not, the read is an entanglement: the
barrier counts it, and calls `manage_entangled`, which pins the object so
that no collection moves it, and returns a pointer to it (following a
forwarding pointer if the object was moved before it was pinned). The
program then goes on with that pointer.

The run-time system keeps two counters for these events in its statistics,
`numDisentanglementChecks` for every slow-path call and `numEntanglements`
for the reads that found entanglement.

## Other checks

Two other operations check pointers in the same way:

* The [write barrier](../em#barriers) checks a pointer as it is stored, and
  pins it if the object it is stored into belongs to a concurrent task.
* A compare-and-swap on an array of pointers (`ArrayP_cas`) checks the old
  value it returns, through `Assignable_decheckObjptr`.

When the run-time system is built without `DETECT_ENTANGLEMENT`,
`Assignable_readBarrier` just returns the field.

{: .note}
> **Not yet checked against the code:**
> * That the basis uses the barrier versions of the primitives everywhere
>   except where `MLton.HM` is called (only the primitive names were
>   checked).
> * How the fast path works when the object read from has been forwarded:
>   the slow path has a comment that the object's header can't be relied on,
>   and this was not followed up.
> * That the code generators other than C emit the same fast path (it is
>   built in RSSA, before code generation, so it should).
