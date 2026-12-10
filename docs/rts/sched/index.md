---
layout: page
title: Scheduling
parent: Runtime System
---

# Scheduling
{: .no_toc }

{: .review }
> Parts of this page are a first draft and may be incomplete or wrong in
> places. What hasn't been checked against the code yet is listed at the end
> of the page.

## Table of Contents
{: .no_toc .text-delta }
1. Table of Contents
{:toc}

MPL's scheduler, **spork**, combines work stealing with heartbeat-based
parallelism management. A fork in the program does not create a parallel task
right away. Instead, each processor receives **tokens** at regular intervals
(heartbeats), and a pending fork becomes a real, stealable task only when the
processor has a token to spend on it. This is meant to keep fine-grained
parallelism cheap without manual granularity control.

Main source location: [`basis-library/schedulers/spork/`](https://github.com/MPLLang/mpl/tree/main/basis-library/schedulers/spork/)

## Sporks

All of the parallel primitives in `ForkJoin` (`par`, `parfor`, `parform`,
`reducem`, `pareduce` and `pareduceBreakExn`) are built on one primitive,
`spork`:

```sml
val spork: {tokenPolicy: TokenPolicy, body: unit -> 'a, spwn: unit -> 'b,
            seq: 'a -> 'c, sync: 'a * 'b -> 'c,
            unstolen: ('a -> 'c) option} -> 'c
```

A spork runs `body` and marks `spwn` as work that may run in parallel.

* If `spwn` is never promoted to a task, the result of `body` goes to `seq`,
  which carries on sequentially.
* If `spwn` is promoted and another processor steals it, the two results are
  combined with `sync`.
* If `spwn` is promoted but nobody steals it, the result of `body` goes to
  `unstolen`, or to `seq` when `unstolen` is `NONE`.

For `par (f, g)`, `body` is `f`, `spwn` is `g`, `seq` runs `g` after `f`, and
`sync` pairs the two results.

## Heartbeats and tokens

Each heartbeat refills the tokens of the processor that receives it (up to
`heartbeat-tokens`), and the processor then promotes pending sporks until it
runs out of tokens or has no pending spork left to promote.
Promoting a spork costs one token. When a spork is entered and the processor
already has a token, it promotes right away (an **eager spawn**) instead of
waiting for the next heartbeat.

When a spork is promoted, its **token policy** decides how the processor's
remaining tokens are split with the new task:

* `TokenPolicyFair`: the new task gets half of them.
* `TokenPolicyKeep`: the new task gets none.
* `TokenPolicyGive`: the new task gets all of them.

Heartbeats are delivered as signals. With few processors, an interval timer
raises `SIGALRM`, and the processor that handles it relays the heartbeat to all
the others with `SIGUSR1`. When there are more processors than the relayer
threshold, the last processor runs no user code: it runs a loop
(`relayerLoop` in `runtime/gc/handler.c`) that broadcasts the heartbeats
instead of the timer, so the program runs on the other processors.

## Work stealing

Each processor keeps its promoted tasks in a deque (`DequeABP.sml`). A
processor that runs out of work picks other processors at random and tries to
steal from their deques. After many failed attempts in a row, it calls
`MLton.GC.collect` and sleeps briefly before trying again.

## Run-time options

These options go between `@mpl` and `--` on the command line of an MPL
executable (see `runtime/gc/init.c`):

* `heartbeat-us <N>`: the interval between heartbeats, in microseconds.
  Default 500.
* `heartbeat-tokens <N>`: the number of tokens a processor has after each
  heartbeat, and the most it can hold. Must be non-negative. Default 30.
* `heartbeat-relayer-threshold <N>`: use a dedicated relayer processor when
  there are more than `N` processors. Must be at least 1. Default 16.
* `heartbeat-stats`: at exit, print timing statistics about heartbeat signals
  and handlers for each processor.

## Promotion

Each spork that has not been promoted yet leaves a **promotable frame** on
the call-stack: the frame that entered it, with an empty data slot for the
spork. Each stack also keeps a **promotion stack** of pointers to these
frames, which the compiled code pushes and pops (see
[Call-Stacks](../mm/stack.html)).

Promotion is always **oldest first**. The heartbeat handler
([`heartbeatHandler`]({% src basis-library/schedulers/spork/Scheduler.sml "fun heartbeatHandler (thread: Thread.t) =" %}))
asks the run-time system whether the interrupted thread has a promotable
frame
([`GC_HH_findNextPromotableFrame`]({% src runtime/gc/thread.c "Bool GC_HH_findNextPromotableFrame(" %})),
which looks at the bottom of the promotion stack
([`getPromoStackOldestPromotableFrame`]({% src runtime/gc/stack.c "pointer getPromoStackOldestPromotableFrame(" %})).
An eager spawn passes `youngestOptimization = true` to
[`tryPromoteNow`]({% src basis-library/schedulers/spork/Scheduler.sml "fun __inline_always__ tryPromoteNow yo =" %})
([here]({% src basis-library/schedulers/spork/Scheduler.sml "tryPromoteNow {youngestOptimization = true});" %})),
but this does not change the policy. A comment in the run-time system
explains why: if a spork is entered while the processor has a spare token,
no older frame can be promotable, since the token would have been spent on
it, so the youngest frame is also the oldest.

No spork is promoted at a depth of 63 or more (the capacity of the deque),
nor, when entanglement detection is on, at a depth of 31 or more
([`depthOkayForDECheck`]({% src basis-library/schedulers/spork/Scheduler.sml "fun depthOkayForDECheck depth =" %})).

To promote,
[`doSpawn`]({% src basis-library/schedulers/spork/Scheduler.sml "fun doSpawn {youngestOptimization: bool}" %}):

1. spends one token, and sets aside the new task's share of the rest, by the
   frame's token policy;
1. makes a **joinpoint**, which holds the left thread, slots for the right
   thread and its result, a counter set to 2, and the tokens given away;
1. calls the run-time system
   ([`GC_HH_forkThread`]({% src runtime/gc/thread.c "objptr GC_HH_forkThread(" %})),
   which stores the joinpoint in the frame's data slot, so that spork is no
   longer promotable, and makes a new thread whose stack holds a copy of the
   frame, with its return address changed to the spork's `spwn` code;
1. pushes the new thread onto the processor's deque, and increments the
   thread's depth.

## Joins

When `body` returns or raises an exception, the compiled code checks the
frame's data slot. If the spork was not promoted, it goes on to `seq` (or
lets the exception through). Otherwise it calls
[`syncEndAtomic`]({% src basis-library/schedulers/spork/Scheduler.sml "fun syncEndAtomic" %})
with the joinpoint, and after an exception raises it again once the join is
done.

* **Fast join.** If the processor can still pop the new thread off the
  bottom of its own deque, nobody stole it. The thread is dropped: it was
  never started, and it is garbage in the current heap, where
  `GC_HH_forkThread` allocated it
  ([`newThread`]({% src runtime/gc/thread.c "GC_thread copied = newThread(s, newStackReserved);" %})).
  After the pop nothing refers to it. The run-time system
  moves the leaf heap up a level and decrements the depth
  ([`GC_HH_joinIntoParentBeforeFastClone`]({% src runtime/gc/thread.c "void GC_HH_joinIntoParentBeforeFastClone(" %})),
  and the result of `body` goes to `unstolen`.
* **Slow join.** Otherwise the two sides meet through the joinpoint's
  counter. The side that finishes first goes back to its scheduler thread.
  The side that finishes second continues: the right side switches to the
  left thread. The left thread then calls
  [`GC_HH_joinIntoParent`]({% src runtime/gc/thread.c "void GC_HH_joinIntoParent(" %}),
  which waits until no processor is running the right thread, merges the
  right thread's heaps into its own, and moves up a level. The two results
  then go to `sync`.

After either join, the entanglement suspects at the new depth are cleared
([`maybeParClearSuspectsAtDepth`]({% src basis-library/schedulers/spork/Scheduler.sml "and maybeParClearSuspectsAtDepth (t, d) =" %})).
With more than 10,000 suspects, the clearing is itself done in parallel,
over groups of chunks.

## Heaps and entanglement

A thief that steals a new thread
([`acquireWork`]({% src basis-library/schedulers/spork/Scheduler.sml "fun acquireWork () : unit =" %}))
copies it into a fresh heap of its own
([`copyThreadWithHeap`]({% src runtime/gc/copy-thread.c "GC_thread copyThreadWithHeap (GC_state s, GC_thread from, size_t used) {" %})),
places that heap at the depth of the fork
([`GC_HH_moveNewThreadToDepth`]({% src runtime/gc/thread.c "void GC_HH_moveNewThreadToDepth(GC_state s, pointer threadp" %})),
and runs the thread one level deeper. The right side then starts a new heap
at that deeper level at once
([`forceLeftHeap`]({% src basis-library/schedulers/spork/Scheduler.sml "val _ = HH.forceLeftHeap(myWorkerId(), thread)" %})).
The forking side only has its depth raised (`HH.setDepth`): it keeps
allocating in its chunk one level up until it needs a new one, when
`HM_HH_extend` makes its heap at the new depth. That is a leftover of an
old optimization with known problems; where it would be unsafe, the
scheduler should call `forceLeftHeap` instead
([Hierarchical Heaps](../mm/heap.html#depths)). Either way each task ends
up allocating in heaps of its own, which are merged into its parent's at
the join.

The deque's indices are depths: its bottom is the depth of the running
thread. A [Local Garbage Collection](../mm/lgc.html) uses this to claim the
depths it collects.

When entanglement detection is on (the default), the scheduler also keeps
the task identities used to detect it (see
[Entanglement Detection and Management](../em)). A promotion gives the
two sides new identities, children of the parent's
([`GC_HH_decheckFork`]({% src runtime/gc/decheck.c "t1.internal.path = (tid.internal.path & ~(1 << h)) | (1 << (h+1));" %})),
and each join turns them back into one.

Finally, a promotion may start a
[Concurrent Garbage Collection](../mm/cgc.html) of the forking thread's
heap, if the collection policy says so. The interrupted thread is then pushed
onto the deque, where any processor can resume it, and the scheduler thread
does the collection.

{: .note}
> **Not yet checked against the code:**
> * Where the compiled code checks the data slot to choose between `seq` and
>   the sync path (the Spoin transfer was not followed into the code
>   generator).
