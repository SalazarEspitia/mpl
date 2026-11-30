/* Copyright (C) 2020 Sam Westrick.
 * Copyright (C) 2014 Ram Raghunathan.
 *
 * MLton is released under a HPND-style license.
 * See the file MLton-LICENSE for details.
 */

/**
 * @file local-heap.c
 *
 * @author Ram Raghunathan
 *
 * This file implements the local heap interface defined in
 * local-heap.h.
 */

#include "local-heap.h"

/************************/
/* Function Definitions */
/************************/
/* Probe (test only, probe-dbg-collect): how often HM_ensureHierarchicalHeapAssurances
 * runs, the time its debug chunk-list walks take, and what HM_HHC_collectLocal does
 * (collections, skips because of the thread's minLocalCollectionDepth, other skips).
 * Printed to stderr every 5 s (from whichever thread passes the mark) and at exit:
 * "dbgprobe: t S eha N walk-ms W chunks K collect C done D skip-floor F skip-other O". */
uint64_t DP_eha, DP_walkNs, DP_chunks, DP_collect, DP_done, DP_skipFloor, DP_skipOther;
static uint64_t DP_start, DP_next;
static uint64_t DP_now(void) {
  struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static void DP_print(uint64_t now) {
  fprintf(stderr, "dbgprobe: t %.1f eha %llu walk-ms %llu chunks %llu collect %llu done %llu"
          " skip-floor %llu skip-other %llu\n",
          (double)(now - DP_start) / 1e9,
          (unsigned long long)__atomic_load_n(&DP_eha, __ATOMIC_RELAXED),
          (unsigned long long)(__atomic_load_n(&DP_walkNs, __ATOMIC_RELAXED) / 1000000),
          (unsigned long long)__atomic_load_n(&DP_chunks, __ATOMIC_RELAXED),
          (unsigned long long)__atomic_load_n(&DP_collect, __ATOMIC_RELAXED),
          (unsigned long long)__atomic_load_n(&DP_done, __ATOMIC_RELAXED),
          (unsigned long long)__atomic_load_n(&DP_skipFloor, __ATOMIC_RELAXED),
          (unsigned long long)__atomic_load_n(&DP_skipOther, __ATOMIC_RELAXED));
}
static void DP_tick(void) {
  uint64_t now = DP_now();
  uint64_t zero = 0;
  if (__atomic_load_n(&DP_start, __ATOMIC_RELAXED) == 0)
    __atomic_compare_exchange_n(&DP_start, &zero, now, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
  uint64_t next = __atomic_load_n(&DP_next, __ATOMIC_RELAXED);
  if (next == 0) {
    __atomic_compare_exchange_n(&DP_next, &next, now + 5000000000ull, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    return;
  }
  if (now >= next && __atomic_compare_exchange_n(&DP_next, &next, now + 5000000000ull, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
    DP_print(now);
}
static __attribute__((destructor)) void DP_report(void) { DP_print(DP_now()); }

#if ASSERT
static void DP_walk(GC_thread thread) {
  uint64_t t0 = DP_now(), n = 0;
  for (HM_HierarchicalHeap cursor = thread->hierarchicalHeap;
       NULL != cursor;
       cursor = cursor->nextAncestor)
  {
    HM_assertChunkListInvariants(HM_HH_getChunkList(cursor));
    for (HM_chunk c = HM_getChunkListFirstChunk(HM_HH_getChunkList(cursor)); c != NULL; c = c->nextChunk) n++;
  }
  __atomic_fetch_add(&DP_walkNs, DP_now() - t0, __ATOMIC_RELAXED);
  __atomic_fetch_add(&DP_chunks, n, __ATOMIC_RELAXED);
}
#endif

void HM_enterLocalHeap (GC_state s) {
  GC_thread thread = getThreadCurrent(s);

  HM_HH_ensureNotEmpty(s, thread);
  s->frontier = HM_HH_getFrontier(thread);
  s->limitPlusSlop = HM_HH_getLimit(thread);
  s->limit = s->limitPlusSlop - GC_HEAP_LIMIT_SLOP;
}

void HM_exitLocalHeap (GC_state s) {
  HM_HH_updateValues(s, getThreadCurrent(s), s->frontier);
}

void HM_ensureHierarchicalHeapAssurances(
  GC_state s,
  bool forceGC,
  size_t bytesRequested,
  bool ensureCurrentLevel)
{
  size_t heapBytesFree = s->limitPlusSlop - s->frontier;
  bool growStack = FALSE;

  /* Record what this call guarantees: the mutator frontier invariant checks
   * thread->bytesNeeded, which would otherwise still hold the thread's last
   * request, possibly larger than this one (the joins, for example, ask for
   * GC_HEAP_LIMIT_SLOP only). Callers that need bytes free afterwards
   * already store or pass bytesNeeded themselves (GC_collect, sequence
   * allocation, thread switches), so for them nothing changes. */
  getThreadCurrent(s)->bytesNeeded = bytesRequested;

  LOG(LM_GLOBAL_LOCAL_HEAP, LL_DEBUGMORE,
      "bytesRequested: %zu, heapBytesFree: %zu",
      bytesRequested,
      heapBytesFree);

  if (!invariantForMutatorStack(s)) {
    growStack = TRUE;
  }

  /* fetch after management heap GC to make sure that I get the updated value */
  GC_thread thread = getThreadCurrent(s);
  __atomic_fetch_add(&DP_eha, 1, __ATOMIC_RELAXED);
  DP_tick();

  /* update hh before modification */
  HM_HH_updateValues(s, thread, s->frontier);

  if (s->limitPlusSlop < s->frontier) {
    DIE("s->limitPlusSlop (%p) < s->frontier (%p)",
        ((void*)(s->limit)),
        ((void*)(s->frontier)));
  }

#if ASSERT
  DP_walk(thread);
#endif

  /* If we want to force a collection, then using a desired scope
   * of 1 will try to collect as much as possible. Otherwise, compute
   * a desired scope based on number of allocations performed. If we
   * haven't allocated too much, then the computed desired scope will
   * be larger than thread->currentDepth, indicating that we should
   * NOT collect right now.
   */
  uint32_t desiredScope = 1;
  if (!forceGC) desiredScope = HM_HH_desiredCollectionScope(s, thread);

  if (desiredScope <= thread->currentDepth)
  {
    /* too much allocated, so let's collect */
    // for(uint32_t i = 2; i < desiredScope; i++) {
    //     CC_collectAtPublicLevel(s, thread, i);
    // }

    HM_HHC_collectLocal(s, desiredScope);

    /* post-collection, the thread might have been moved? */
    thread = getThreadCurrent(s);

    if (NULL == thread->currentChunk) {
      /* collected everything! */
      s->frontier = NULL;
      s->limitPlusSlop = NULL;
      s->limit = NULL;
    } else {
      /* SAM_NOTE: I don't use HM_HH_getFrontier/Limit here, because these have
       * assertions for the chunk frontier invariant, which might be violated
       * here. */
      s->frontier = HM_getChunkFrontier(thread->currentChunk);
      s->limitPlusSlop = HM_getChunkLimit(thread->currentChunk);
      s->limit = s->limitPlusSlop - GC_HEAP_LIMIT_SLOP;
    }

    /* Thread/stack may have been copied during GC, so need to update */
    setGCStateCurrentThreadAndStack (s);
  }

  if (growStack) {
    LOG(LM_GLOBAL_LOCAL_HEAP, LL_DEBUG, "growing stack");
#if ASSERT
    assert(NULL == s->frontier || HM_getChunkOf(s->frontier) == thread->currentChunk);
    pointer frontierBefore = s->frontier;
#endif
    growStackCurrent(s);
#if ASSERT
    assert(NULL == s->frontier || HM_getChunkOf(s->frontier) == thread->currentChunk);
    assert(s->frontier == frontierBefore);
#endif
    setGCStateCurrentThreadAndStack(s);
  }

  /* Determine if we need to extend to accommodate bytesRequested (and possibly
   * ensureCurrentLevel */
  /* SAM_NOTE: TODO: clean this shit up */
  if (NULL == thread->currentChunk ||
      (ensureCurrentLevel && HM_HH_getDepth(HM_getLevelHead(thread->currentChunk)) != thread->currentDepth) ||
      HM_getChunkFrontier(thread->currentChunk) >= (pointer)thread->currentChunk + HM_BLOCK_SIZE - GC_SEQUENCE_METADATA_SIZE ||
      !thread->currentChunk->mightContainMultipleObjects ||
      (size_t)(s->limitPlusSlop - s->frontier) < bytesRequested)
  {
    if (!HM_HH_extend(s, thread, bytesRequested)) {
      DIE("Ran out of space for Hierarchical Heap!");
    }
    s->frontier = HM_HH_getFrontier(thread);
    s->limitPlusSlop = HM_HH_getLimit(thread);
    s->limit = s->limitPlusSlop - GC_HEAP_LIMIT_SLOP;
  }

#if ASSERT
  DP_walk(thread);
#endif

  assert((size_t)s->limitPlusSlop - (size_t)s->frontier >= bytesRequested);
  assert(invariantForMutatorFrontier (s));
  assert(invariantForMutatorStack (s));
}
