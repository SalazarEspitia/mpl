---
layout: page
title: Read Barrier
parent: Memory Management
---

# Read Barrier
{: .no_toc }

{: .review }
> This page is a first draft and may be incomplete or wrong in places. What
> hasn't been checked against the code yet is listed at the end of the page.

## Table of Contents
{: .no_toc .text-delta }
1. Table of Contents
{:toc}

The **read barrier** is the code that runs when a program reads a pointer
out of a mutable object: a `ref` or an array. It is the main way MPL
detects that a task is about to see an object allocated by a concurrent
task, that is, how it detects **entanglement** (see
[Entanglement Detection and Management](../em)). The ideas behind it are in
the paper "Entanglement Detection with Near-Zero Cost" (see
[Resources](../../resources.html#papers)).

The barrier has a fast path in the compiled code, enough for objects that
are not entanglement suspects, and a slow path in the run-time system.

## Which reads have a barrier

The primitives `Ref_deref` and `Array_sub` carry a flag `readBarrier`, which
is true for the versions the Basis Library uses. In the SSA2 intermediate
language a read becomes a `Select` with that flag. The basis also has
variants without the barrier, `Ref_deref_noReadBarrier` and
`Array_sub_noReadBarrier`, reached only through
[`MLton.HM.refDerefNoBarrier`]({% src basis-library/primitive/prim-mlton.sml "val refDerefNoBarrier : 'a ref -> 'a =" %})
and `MLton.HM.arraySubNoBarrier`, which only the scheduler uses. The rest of
the Basis Library reads through `Ref_deref` and `Array_sub`, with the
barrier.

The barrier is emitted only when entanglement detection is on and the value
read is a pointer. Detection is on by default; the compiler option
`-detect-entanglement false` turns it off, and the program is then linked
with a run-time system built without `DETECT_ENTANGLEMENT`.

## The fast path

The compiler emits the barrier when it translates SSA2 to RSSA
([`ssa2-to-rssa.fun`]({% src mlton/backend/ssa2-to-rssa.fun "| S.Exp.Select {base, offset, readBarrier} =>" "loop (i - 1, new_ss, new_transfer)" %})).
For each such read it generates:

1. the read itself, done optimistically;
1. a test of bit 30 (`0x40000000`) in the [header](header.html) of the
   object read from: the **suspect** bit;
1. if the bit is clear, a jump to the rest of the code with the value read;
1. if it is set, a call to the run-time system, whose result replaces the
   value read.

So a read from an object that is not an entanglement suspect costs one load
of its header, a mask, a shift and a branch. Since this is built in RSSA,
before code generation, every code generator emits the same fast path. In
the C code the call goes through
[`GC_readBarrier`]({% src include/c-chunk.h "static inline Objptr GC_readBarrier(CPointer s, Objptr obj, CPointer field) {" %});
the vibe code generators call `Assignable_readBarrier` directly
([`vibe-amd64-codegen.fun`]({% src mlton/codegen/vibe-amd64-codegen/vibe-amd64-codegen.fun '"GC_readBarrier" => "Assignable_readBarrier"' %})).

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

The run-time system keeps two counters for these events in its statistics:
`numDisentanglementChecks`, raised by each slow-path call and each pointer
compare-and-swap, and `numEntanglements`, raised for each entanglement found
by the read barrier, the write barrier or a compare-and-swap.

## Other checks

Two other operations check pointers in the same way:

* The [write barrier](../em#barriers) checks a pointer as it is stored. If
  the object it is stored into was allocated by a concurrent task, it
  manages the pointer as entangled; it also pins the target of every
  down-pointer.
* A compare-and-swap on a pointer in a `ref` or an array (`RefP_cas`,
  `ArrayP_cas`) checks the old value it returns, through
  `Assignable_decheckObjptr`.

When the run-time system is built without `DETECT_ENTANGLEMENT`,
`Assignable_readBarrier` just returns the field.

{: .note}
> **Not yet checked against the code:**
> * That the reads the SSA optimizer builds without a barrier (in
>   `ref-flatten.fun` and `deep-flatten.fun`) never read a mutable pointer
>   field that needs one.
> * How the fast path works when the object read from has been forwarded:
>   the slow path has a comment that the object's header can't be relied on,
>   and this was not followed up.
