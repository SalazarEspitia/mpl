/* Copyright (C) 2020 Sam Westrick
 * Copyright (C) 1999-2017 Henry Cejtin, Matthew Fluet, Suresh
 *    Jagannathan, and Stephen Weeks.
 * Copyright (C) 1997-2000 NEC Research Institute.
 *
 * MLton is released under a HPND-style license.
 * See the file MLton-LICENSE for details.
 */

#ifndef ASSIGN_H
#define ASSIGN_H

#if (defined (MLTON_GC_INTERNAL_BASIS))

#include "hierarchical-heap.h"

PRIVATE void Assignable_writeBarrier(
  GC_state s, objptr dst, objptr* field, objptr src
  );

PRIVATE void Assignable_writeBarrierStore(
  GC_state s, objptr dst, objptr* field, objptr src
  );

PRIVATE objptr Assignable_readBarrier(
  GC_state s, objptr dst, objptr* field
  );

PRIVATE objptr Assignable_decheckObjptr(GC_state s, objptr dst, objptr src);

PRIVATE objptr Assignable_casObjptr(
  GC_state s, objptr dst, objptr* field, objptr x, objptr y
  );

#endif  /* MLTON_GC_INTERNAL_BASIS */

#if (defined (MLTON_GC_INTERNAL_FUNCS))

/* The entangled-read window: see assign.c. */
void Assignable_initEntangledReads(GC_state s);
void Assignable_waitForEntangledReads(GC_state s);

#endif  /* MLTON_GC_INTERNAL_FUNCS */

#endif  /* ASSIGN_H */
