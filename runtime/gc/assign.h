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

PRIVATE objptr Assignable_readBarrier(
  GC_state s, objptr dst, objptr* field
  );

PRIVATE objptr Assignable_decheckObjptr(GC_state s, objptr dst, objptr src);

/* probe-f1-cas: measurement only (probe-f1.c) */
PRIVATE objptr Probe_f1Cas(GC_state s, objptr dst, objptr x, objptr res, uint32_t kind);
PRIVATE void Probe_f1Report(int32_t round);

#endif  /* MLTON_GC_INTERNAL_BASIS */

#endif  /* ASSIGN_H */
