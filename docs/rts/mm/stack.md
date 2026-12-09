---
layout: page
title: Call-Stacks
parent: Memory Management
---

# Call-Stacks

Each thread has a **call-stack**: a heap object that holds the frames of
the functions the thread is running. MPL inherits its stacks from MLton,
where a stack is an ordinary object in the heap, with its own
[header](header.html) and a `STACK_TAG` [object type](obj-type-table.html).
MPL adds one thing to every stack: a **promotion stack**, which lists the
frames where a [spork](../sched) may be promoted.

## Layout

A stack object
([`GC_stack`]({% src runtime/gc/stack.h "typedef struct GC_stack {" %}))
has these fields, after its header:

* `markTop` and `markIndex`, used only while marking (inherited from
  MLton's mark-compact collector);
* `promoStackTop` and `promoStackBot`, the two ends of the promotion stack;
* `reserved`, the number of bytes reserved for frames;
* `promoStackReserved`, the number of bytes reserved for the promotion
  stack;
* `used`, the number of bytes of frames in use.

The fields are followed by `reserved` bytes for frames, which grow upward
from the bottom, and then by `promoStackReserved` bytes for the promotion
stack. The space for the promotion stack is sized for the most promotable
frames that could fit in `reserved` bytes, taking a frame to be at least a
return address and one pointer
([`desiredPromoStackReserved`]({% src runtime/gc/stack.c "size_t desiredPromoStackReserved(" %})).

## Frames

A frame is identified by the return address at its top. The return address
gives a frame index, and the index gives a
[`GC_frameInfo`]({% src runtime/gc/frame.h "typedef const struct GC_frameInfo {" %}):

* `kind`: a continuation, a return from C, a function entry, an exception
  handler, or a spork's `spwn` code (`CONT_FRAME`, `CRETURN_FRAME`,
  `FUNC_FRAME`, `HANDLER_FRAME`, `SPORK_SPWN_FRAME`);
* `offsets`: the offsets of the frame's slots that hold pointers, which is
  how a collection finds the pointers in a stack;
* `size`: the frame's size in bytes;
* `sourceSeqIndex`: for profiling;
* `sporkInfo`: for a frame inside one or more sporks, a
  [`GC_sporkInfo`]({% src runtime/gc/frame.h "typedef const struct GC_sporkInfo {" %})
  with the number of nested sporks (`nest`), the offset of their data slots,
  each spork's token policy, and the return address of each spork's `spwn`
  code.

A frame is **promotable** if one of its spork data slots does not yet hold a
pointer
([`frameIsPromotable`]({% src runtime/gc/stack.c "bool frameIsPromotable(GC_state s, pointer cursor) {" %})):
promotion stores the spork's joinpoint there.

## The promotion stack

The promotion stack holds pointers to frames of the same stack, the oldest at
the bottom. The comment on
[`GC_stack`]({% src runtime/gc/stack.h "/* Promotion Stack: Each slot is a pointer to a promotable frame of this" %})
gives the protocol:

* At every call from inside a spork's `body`, the compiled code pushes a
  pointer to the calling frame, which is now promotable.
* When the call returns to the spork unpromoted, the entry is popped.
* When it returns after a promotion, the entry is popped, and the bottom is
  set to the top.
* At a promotion, the bottom moves up past the promoted frame.

In the C code generator these are
[`promoStackPush`]({% src mlton/codegen/c-codegen/c-codegen.fun "fun promoStackPush () =" %})
and `promoStackPop`; after a pop, the bottom is clipped to the top if it
was above it
([`promoStackMaybeChopBot`]({% src mlton/codegen/c-codegen/c-codegen.fun "fun promoStackMaybeChopBot () =" %})).

To find a frame to promote, the run-time system reads the bottom entry
([`getPromoStackOldestPromotableFrame`]({% src runtime/gc/stack.c "pointer getPromoStackOldestPromotableFrame(" %})),
skipping entries whose frames are no longer promotable; there should be at
most one. After a promotion it moves the bottom up the same way
([`updatePromoStackOldestPromotableFrame`]({% src runtime/gc/stack.c "void updatePromoStackOldestPromotableFrame(" %})).
So finding the oldest promotable frame takes constant time, however deep the
stack is.

When a spork is promoted, the new thread's stack starts with a copy of just
the promoted frame
([`copyStackFrameToNewStack`]({% src runtime/gc/stack.c "void copyStackFrameToNewStack (" %})),
with its return address changed to the spork's `spwn` code.

## Growing

The mutator's stack must satisfy
[`invariantForMutatorStack`]({% src runtime/gc/invariant.c "bool invariantForMutatorStack (GC_state s) {" %}):
the top frame fits below the limit, both ends of the promotion stack are in
their space, and the stack has a [chunk](chunk.html) of its own. When the
compiled code finds the stack too small, it calls the run-time system, and
[`HM_ensureHierarchicalHeapAssurances`]({% src runtime/gc/local-heap.c "growStackCurrent(s);" %})
grows it with
[`growStackCurrent`]({% src runtime/gc/garbage-collection.c "void growStackCurrent(GC_state s) {" %}).
The new size is `stack-current-grow-ratio` (2.0 by default) times the old,
or the minimum needed if that is larger. If the stack's chunk is big
enough, the stack grows in place, and the promotion stack is moved up to
its new place after the frames. Otherwise a new chunk is allocated, in the
heap at the same depth, and the stack is copied there.

Stacks are not shrunk: the code to shrink them during a
[Local Garbage Collection](lgc.html) is turned off, because it assumes the
stack is copied, which stacks in chunks of their own are not. The run-time
options for shrinking, inherited from MLton, are still accepted.

## Other uses

A [Concurrent Garbage Collection](cgc.html) takes a copy of the thread's
stack as part of its snapshot, since the thread goes on changing its own
stack while the collection runs.

{: .note}
> **Not yet checked against the code:**
> * That the push happens at every call from inside a `body`: the C code
>   generator pushes at calls whose return block has `sporkInfo`, and the
>   other code generators were not read.
> * That at most one entry is ever skipped when reading the bottom (the code
>   warns at two, and stops only in builds with assertions).
> * What becomes of the old chunk when a stack is copied to a new one.
> * The meaning of each frame kind beyond its name.
