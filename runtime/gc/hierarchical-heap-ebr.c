/* Copyright (C) 2021 Sam Westrick
 * Copyright (C) 2022 Jatin Arora
 *
 * MLton is released under a HPND-style license.
 * See the file MLton-LICENSE for details.
 */

#if (defined (MLTON_GC_INTERNAL_FUNCS))

void HH_EBR_enterQuiescentState(GC_state s) {
  EBR_enterQuiescentState(s, s->hhEBR);
}

/* hhEBR also takes CC root lists (HH_EBR_retireStack), tagged in bit 0. */
void freeUnionFind (GC_state s, void *ptr) {
  if ((uintptr_t)ptr & 1) {
    CC_stack* stack = (CC_stack*)((uintptr_t)ptr & ~(uintptr_t)1);
    CC_stack_free(s, stack);
    free(stack);
    return;
  }
  HM_UnionFindNode hufp = (HM_UnionFindNode)ptr;
  assert(hufp->payload != NULL);
  freeFixedSize(getHHAllocator(s), hufp->payload);
  freeFixedSize(getUFAllocator(s), hufp);
}

void HH_EBR_init(GC_state s) {
  s->hhEBR = EBR_new(s, &freeUnionFind);
}


void HH_EBR_leaveQuiescentState(GC_state s) {
  EBR_leaveQuiescentState(s, s->hhEBR);
}

void HH_EBR_retire(GC_state s, HM_UnionFindNode hhuf) {
  assert(0 == ((uintptr_t)hhuf & 1));
  EBR_retire(s, s->hhEBR, (void *)hhuf);
}

/* A barrier reaches a heap's root list only through the heap record, so the
 * list needs the record's grace period. */
void HH_EBR_retireStack(GC_state s, CC_stack* stack) {
  assert(0 == ((uintptr_t)stack & 1));
  EBR_retire(s, s->hhEBR, (void *)((uintptr_t)stack | 1));
}

#endif // MLTON_GC_INTERNAL_FUNCS
