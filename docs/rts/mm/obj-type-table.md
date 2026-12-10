---
layout: page
title: Object Type Table
parent: Memory Management
---

# Object Type Table
{: .no_toc }

## Table of Contents
{: .no_toc .text-delta }
1. Table of Contents
{:toc}

The **object type table** is an array, emitted by the compiler into every
program, that describes the layout of each type of
[Heap Object](object.html). The [header](header.html) of every object holds an
index into this table, the **object type index**. The run-time system reads
the table to learn an object's kind, its size, and which of its fields are
pointers.

This page describes the code as of commit `10112587c`.

## Entries

Each entry is a
[`GC_objectType`]({% src runtime/gc/object.h "typedef const" "} *GC_objectType;" %}),
defined in `runtime/gc/object.h`. Its fields, in order, are all `const`:

* `tag` (`GC_objectTypeTag`): the kind of object, one of `NORMAL_TAG`,
  `SEQUENCE_TAG`, `STACK_TAG` and `WEAK_TAG`
  ([`GC_objectTypeTag`]({% src runtime/gc/object.h "typedef enum" "} GC_objectTypeTag;" %})).
  A comment asks to keep it first, at offset zero, because it is used most
  often.
* `hasIdentity` (`bool`): whether the object has mutable fields, in which case
  it may not be hash-consed. The run-time system reads it through `isMutable`
  and `isMutableH`
  ([`object.c`](https://github.com/MPLLang/mpl/blob/10112587ce05b4c2d0eeee37ff002a373960927d/runtime/gc/object.c#L103-L115)).
* `bytesNonObjptrs` (`uint16_t`): the number of bytes of non-pointer data.
* `numObjptrs` (`uint16_t`): the number of object pointers.

The last two fields are read according to the tag
([`object.h`](https://github.com/MPLLang/mpl/blob/10112587ce05b4c2d0eeee37ff002a373960927d/runtime/gc/object.h#L122-L142)):

* **Normal objects**: they describe the whole payload. The non-pointer data
  comes first, then the pointers
  ([`object.h`](https://github.com/MPLLang/mpl/blob/10112587ce05b4c2d0eeee37ff002a373960927d/runtime/gc/object.h#L93-L106)).
* **Sequence objects**: they describe a single element.
* **Stack objects**: the two fields are not used. A stack's size comes from
  the stack itself.
* **Weak objects**: they are read as for a normal object. (MPL does not
  support weak objects; see the note on [Heap Objects](object.html).)

For example,
[`objectSize`]({% src runtime/gc/object.c "size_t objectSize(GC_state" "^}" %})
computes the payload size of a normal object as `bytesNonObjptrs` plus
`numObjptrs` times the size of an object pointer.

## From header to entry

Bits 1-19 of a header hold the object type index
([`TYPE_INDEX_MASK`]({% src runtime/gc/object.h "#define GC_VALID_HEADER_MASK" "#define TYPE_INDEX_SHIFT   1" %})),
so a program can have up to 2<sup>19</sup> object types.
[`splitHeader`]({% src runtime/gc/object.c "void splitHeader(GC_state" "^}" %})
looks up an entry like this:

```c
GC_header header = getHeader(p);                          // p points to an object
unsigned int objectTypeIndex =
  (header & TYPE_INDEX_MASK) >> TYPE_INDEX_SHIFT;         // bits 1-19
GC_objectType objectType =
  &(s->objectTypes[objectTypeIndex]);                     // the entry
```

In the other direction,
[`buildHeaderFromTypeIndex`]({% src runtime/gc/object.c "GC_header buildHeaderFromTypeIndex" "}" %})
makes a header from an index: the index shifted left by one, with bit 0 set.
The compiler builds header constants the same way
([`Runtime.typeIndexToHeader`](https://github.com/MPLLang/mpl/blob/10112587ce05b4c2d0eeee37ff002a373960927d/mlton/backend/runtime.fun#L137-L147),
used by
[`ObjptrTycon.toHeader`]({% src mlton/backend/objptr-tycon.fun "fun toHeader" "WordX.fromWord (Runtime.typeIndexToHeader (index opt), WordSize.objptrHeader ())" %})).
The other header bits are described on the [Object Headers](header.html)
page.

The table and its length are the `GC_state` fields
[`objectTypes` and `objectTypesLength`]({% src runtime/gc/gc_state.h "GC_objectType" "uint32_t objectTypesLength; /* Cardinality of objectTypes array. */" %}).
At startup, the `Initialize` macro in `include/common-main.h` sets them from
the program's
[`objectTypes` array]({% src include/common-main.h "s->objectTypes =" "s->objectTypesLength = cardof(objectTypes);                     \" %}).

## Fixed entries

The first eleven indices are fixed in every program: they are constants in
[`object.h`](https://github.com/MPLLang/mpl/blob/10112587ce05b4c2d0eeee37ff002a373960927d/runtime/gc/object.h#L150-L163),
and the compiler puts the matching types first, in the same order
([`ObjectType.basic`]({% src mlton/backend/rep-type.fun "val basic = fn" "end" %})).
The layouts of entries 1 (thread) and 2 (weak gone) depend on the target, and
the thread entry's also on `-detect-entanglement`.

| Index | Constant | Type |
|---|---|---|
| 0 | `STACK_TYPE_INDEX` | a call-stack |
| 1 | `THREAD_TYPE_INDEX` | a thread (a normal object with identity) |
| 2 | `WEAK_GONE_TYPE_INDEX` | a weak object with no target |
| 3 | `REAL32_VECTOR_TYPE_INDEX` | a sequence of `Real32` |
| 4 | `REAL64_VECTOR_TYPE_INDEX` | a sequence of `Real64` |
| 5 | `WORD8_VECTOR_TYPE_INDEX` | a sequence of `Word8` |
| 6 | `WORD32_VECTOR_TYPE_INDEX` | a sequence of `Word32` |
| 7 | `WORD16_VECTOR_TYPE_INDEX` | a sequence of `Word16` |
| 8 | `WORD64_VECTOR_TYPE_INDEX` | a sequence of `Word64` |
| 9 | `FILL0_NORMAL_TYPE_INDEX` | a normal object with no fields |
| 10 | `FILL8_NORMAL_TYPE_INDEX` | a normal object with one 64-bit word |

The run-time system uses these indices for the objects it makes itself,
through macros such as `GC_STACK_HEADER` and `GC_THREAD_HEADER`
([`object.h`]({% src runtime/gc/object.h "#define GC_STACK_HEADER" "#define GC_FILL8_NORMAL_HEADER buildHeaderFromTypeIndex (FILL8_NORMAL_TYPE_INDEX)" %})).
The two fill types are used by
[`fillGap`]({% src runtime/gc/gap.c "/* SAM_NOTE:" "^}" %}),
which fills a gap in memory with dummy objects. A comment there says it hasn't
been tested much, and nothing calls it.

## How the compiler builds the table

The table is made in the backend, while the program is translated from SSA2 to
RSSA:

1. `PackedRepresentation` chooses how values are represented, and collects
   the object types of the heap objects it lays out
   ([`packed-representation.fun`](https://github.com/MPLLang/mpl/blob/10112587ce05b4c2d0eeee37ff002a373960927d/mlton/backend/packed-representation.fun#L2723-L2738)).
1. `Ssa2ToRssa` puts the fixed types first, followed by these, and numbers
   each type by its position
   ([`ssa2-to-rssa.fun`]({% src mlton/backend/ssa2-to-rssa.fun "val objectTypes = Vector.concat" "(objectTypes, fn (i, (opt, _)) => ObjptrTycon.setIndex (opt, i))" %})).
   For `Array_alloc {raw = true}`, it also makes a sequence type with every
   pointer replaced by plain bits
   ([`allocRawOpt`]({% src mlton/backend/ssa2-to-rssa.fun "val newObjectTypes" "^end" %})),
   and adds these types
   [at the end]({% src mlton/backend/ssa2-to-rssa.fun "objectTypes = Vector.concat [objectTypes," %}).

The table then travels with the program to the code generator.
[`ObjectType.toRuntime`](https://github.com/MPLLang/mpl/blob/10112587ce05b4c2d0eeee37ff002a373960927d/mlton/backend/rep-type.fun#L673-L714)
turns each type into the run-time form. For a normal object or a sequence,
`bytesNonObjptrs` counts the bytes before the first pointer, and `numObjptrs`
counts the components from the first pointer on.

Every code generator writes the table through the C code generator's
`outputDeclarations`
([`c-codegen.fun`](https://github.com/MPLLang/mpl/blob/10112587ce05b4c2d0eeee37ff002a373960927d/mlton/codegen/c-codegen/c-codegen.fun#L1962-L1968));
the native and LLVM code generators call it too.
There,
[`declareObjectTypes`]({% src mlton/codegen/c-codegen/c-codegen.fun "fun declareObjectTypes" "end)" %})
prints the table as a static C array, one entry per line, with its index in a
comment
([`declareArray`]({% src mlton/codegen/c-codegen/c-codegen.fun "fun declareArray" '; print "};\n")' %})).

Compiling a program with `-keep g` keeps the generated files, the table among
them
([`main.fun`]({% src mlton/main/main.fun '(Normal, "keep",' '| "g" => keepGenerated := true' %})).
The lines below were not copied from such a file. They are some of the fixed
entries as `declareObjectTypes` prints them, worked out from the code above;
`N` stands for the number of entries, and `...` for the lines left out.

```c
static const struct GC_objectType objectTypes[N] = {
	 /* 0: */ {STACK_TAG, FALSE, 0, 0},
	 ...
	 /* 3: */ {SEQUENCE_TAG, FALSE, 4, 0},
	 ...
	 /* 5: */ {SEQUENCE_TAG, FALSE, 1, 0},
	 ...
	 /* 9: */ {NORMAL_TAG, FALSE, 0, 0},
	 /* 10: */ {NORMAL_TAG, FALSE, 8, 0},
	 ...
};
```
