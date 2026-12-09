---
layout: page
title: Compiler
---

# Compiler

The MPL **compiler** is MLton, a whole-program optimizing compiler for
Standard ML, extended for parallelism. It takes a program as a whole, through
a series of intermediate languages, down to C or assembly, and links it with
the [run-time system](../rts). Most of its design is MLton's, described in
MLton's [compiler overview](http://mlton.org/CompilerOverview). This page
covers the passes and what MPL adds to them.

Main source location: [`mlton/`](https://github.com/MPLLang/mpl/tree/main/mlton)

## Passes

The passes are put together in
[`compile.fun`]({% src mlton/main/compile.fun "fun mkCompile {outputC, outputLL, outputS} =" %}).
Each one translates the program into the next intermediate language, or
simplifies it within one:

1. **Front end.** Parsing and elaboration (type checking) of the ML Basis
   files and the program, into **CoreML**.
1. **Defunctorize**, into **XML**: an explicitly typed, polymorphic
   language, without modules. Then XML simplification.
1. **Monomorphise**, into **SXML**: the same language, with every
   polymorphic function copied for each type it is used at. Then SXML
   simplification.
1. **Closure conversion**, into **SSA**: a first-order language in static
   single assignment form. Then the SSA optimizer, which does most of the
   work of optimizing the program.
1. **To SSA2**, a variant of SSA with a more explicit view of objects, and
   its simplifier.
1. **To RSSA**, which represents values and objects as they are laid out in
   memory, and its simplifier.
1. **Backend**, into **Machine**, which allocates registers and stack slots.
1. **Code generation**.

## Code generators

MPL has three
([`compile.fun`]({% src mlton/main/compile.fun "VibeAmd64Codegen.output {program = machine," %})),
chosen with `-codegen`:

* `c` (the default) writes C, which a C compiler then compiles;
* `vibe-amd64` and `vibe-arm64` write assembly for x86-64 and 64-bit ARM.

MLton's native x86, amd64 and LLVM code generators are not supported by
MPL, and are commented out.

## What MPL adds

**Sporks.** A [spork](../rts/sched) is a primitive of the compiler, in three
versions, one per token policy (`spork_fair`, `spork_keep` and `spork_give`,
see
[`prim.fun`]({% src mlton/atoms/prim.fun '| Spork {tokenSplitPolicy=0w0} => "spork_fair"' %})).
Closure conversion turns each spork into two SSA transfers:

* [`Spork`]({% src mlton/ssa/ssa-tree.sig "| Spork of {spid: Spid.t, cont: Label.t, spwn: Label.t}" %})
  enters the spork, with a label for its `body` and one for its `spwn`;
* `Spoin` ends the `body`, and goes to `seq` or `sync` depending on whether
  the spork was promoted.

These stay in the program down to the backend. There, each stack frame
inside one or more sporks gets **spork info**
([`SporkNesting`]({% src mlton/backend/spork-nesting.fun "functor SporkNesting (S : SPORK_NESTING_STRUCTS): SPORK_NESTING =" %})):
how many sporks are nested at that point, where their data slots are, their
token policies, and the code address of each `spwn`. The run-time system
reads this to find and promote sporks (see
[Call-Stacks](../rts/mm/stack.html)). The code generators also emit the code
that keeps each stack's promotion stack up to date.

**Barriers.** When it translates SSA2 to RSSA, the compiler adds:

* a write barrier, a call to `GC_writeBarrier`, at stores of pointers into
  mutable objects;
* a read barrier at reads of pointers from mutable objects, when
  entanglement detection is on (see [Read Barrier](../rts/mm/read-barrier.html)).

With `-detect-entanglement true` (the default), the program is linked with
the version of the run-time system built to detect entanglement. See
[Entanglement Detection and Management](../rts/em).

**Objects.** The compiler emits a table of the program's object types, which
the run-time system reads to find the pointers in each object (see
[Object Type Table](../rts/mm/obj-type-table.html)).

{: .note}
> **Not yet checked against the code:**
> * The one-line descriptions of the intermediate languages and of what the
>   Machine pass does (from MLton's design, not re-read in this code).
> * That every store of a pointer into a mutable object gets a write
>   barrier (the exceptions, such as the `noWriteBarrier` primitives, were
>   not listed).
> * That all code generators emit the same promotion-stack code
>   (the vibe code generators refer to the promotion stack, but only the C
>   code generator was read closely).
> * The passes that drop sporks, which exist but were not checked for when
>   they run.
