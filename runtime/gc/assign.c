/* Copyright (C) 2019-2021 Sam Westrick
 * Copyright (C) 1999-2017 Henry Cejtin, Matthew Fluet, Suresh
 *    Jagannathan, and Stephen Weeks.
 * Copyright (C) 1997-2000 NEC Research Institute.
 *
 * MLton is released under a HPND-style license.
 * See the file MLton-LICENSE for details.
 */
#ifdef DETECT_ENTANGLEMENT

objptr Assignable_decheckObjptr(GC_state s, objptr dst, objptr src)
{
  s->cumulativeStatistics->numDisentanglementChecks++;
  objptr new_src = src;
  pointer dstp = objptrToPointer(dst, NULL);
  HM_HierarchicalHeap dstHH = HM_getLevelHead(HM_getChunkOf(dstp));

  if (!isObjptr(src) || HM_HH_getDepth(dstHH) == 0 || !ES_contains(NULL, dst))
  {
    return src;
  }

  // HM_EBR_leaveQuiescentState(s);
  if (!decheck(s, src))
  {
    assert (isMutable(s, dstp));
    s->cumulativeStatistics->numEntanglements++;
    new_src = manage_entangled(s, src, getThreadCurrent(s)->decheckState);
    assert (isPinned(new_src));
  }
  // HM_EBR_enterQuiescentState(s);
  assert (!hasFwdPtr(objptrToPointer(new_src, NULL)));
  return new_src;
}

objptr Assignable_readBarrier(
  GC_state s,
  objptr obj,
  objptr *field)
{
// can't rely on obj header becaues it may be forwarded.

  s->cumulativeStatistics->numDisentanglementChecks++;
  objptr ptr = __atomic_load_n(field, __ATOMIC_ACQUIRE);
  pointer objp = objptrToPointer(obj, NULL);
  HM_HierarchicalHeap objHH = HM_getLevelHead(HM_getChunkOf(objp));
  if (!isObjptr(ptr) || HM_HH_getDepth(objHH) == 0 || !ES_contains(NULL, obj))
  {
    return ptr;
  }
  // HM_EBR_leaveQuiescentState(s);
#if ASSERT && defined(DETECT_ENTANGLEMENT)
  { /* probe-tac (test only): the first 60 checks of a suspect container */
    static int tacReads = 0;
    if (__atomic_fetch_add(&tacReads, 1, __ATOMIC_RELAXED) < 60) {
      pointer pp = objptrToPointer(ptr, NULL);
      fprintf(stderr, "tac-read: proc %u tid %016llx obj %p depth %u -> ptr %p depth %u chunk tid %016llx pin %d ud %u decheck %d\n",
        s->procNumber, (unsigned long long)getThreadCurrent(s)->decheckState.bits,
        (void*)objp, HM_HH_getDepth(objHH), (void*)pp,
        HM_HH_getDepth(HM_getLevelHead(HM_getChunkOf(pp))),
        (unsigned long long)HM_getChunkOf(pp)->decheckState.bits,
        (int)pinType(getHeader(pp)), unpinDepthOfH(getHeader(pp)), (int)decheck(s, ptr));
    }
  }
#endif
  if (!decheck(s, ptr))
  {
    assert (ES_contains(NULL, obj));
    // assert (isMutable(s, obj));
    // if (!ES_contains(NULL, obj))
    // {
    //   if (!decheck(s, obj)) {
    //     assert (false);
    //   }
    //   assert(isPinned(ptr));
    //   assert(!hasFwdPtr(ptr));
    //   assert(pinType(getHeader(ptr)) == PIN_ANY);
    // }
    s->cumulativeStatistics->numEntanglements++;
    ptr = manage_entangled(s, ptr, getThreadCurrent(s)->decheckState);
  }
  // HM_EBR_enterQuiescentState(s);
  assert (!hasFwdPtr(objptrToPointer(ptr, NULL)));

  return ptr;
}

#else

objptr Assignable_decheckObjptr(GC_state s, objptr dst, objptr src) {
  (void) s;
  (void) dst;
  return src;
}

objptr Assignable_readBarrier(
  GC_state s,
  objptr obj,
  objptr *field) {
  (void)s;
  (void)obj;
  return *field;
}
#endif

static inline bool decheck_opt_fast (GC_state s, pointer p) {
  HM_HierarchicalHeap hh = HM_getLevelHead(HM_getChunkOf(p));
  return (hh->depth <= 1) || hh == getThreadCurrent(s)->hierarchicalHeap;
}



#if ASSERT && defined(DETECT_ENTANGLEMENT)
#include <execinfo.h>
/* probe-tac (test only): where heap h sits relative to the current thread. */
static const char *tacWhere(GC_state s, HM_HierarchicalHeap h, uint32_t *d) {
  for (HM_HierarchicalHeap c = getThreadCurrent(s)->hierarchicalHeap; c != NULL; c = c->nextAncestor) {
    *d = HM_HH_getDepth(c);
    if (c == h) return "spine";
    for (HM_HierarchicalHeap x = c->subHeapForCC; x != NULL; x = x->subHeapForCC)
      if (x == h) return "forCC";
    for (HM_HierarchicalHeap x = c->subHeapCompletedCC; x != NULL; x = x->subHeapCompletedCC)
      if (x == h) return "completedCC";
  }
  *d = 0;
  return "off-thread";
}

/* probe-tac (test only): the barrier is about to check an unpinned source. */
static void tacBarrier(GC_state s, objptr dst, objptr src,
                       HM_HierarchicalHeap dstHH, HM_HierarchicalHeap srcHH) {
  GC_header sh = getHeader(objptrToPointer(src, NULL));
  if (pinType(sh) == PIN_ANY) return;
  GC_header dh = getHeader(objptrToPointer(dst, NULL));
  uint32_t sd = 0, dd = 0;
  const char *sw = tacWhere(s, srcHH, &sd), *dw = tacWhere(s, dstHH, &dd);
  fprintf(stderr,
    "tac-barrier: proc %u thread depth %u tid %016llx | src %p depth %u %s(at %u) cc %d pin %d ud %u chunk tid %016llx"
    " | dst %p depth %u %s(at %u) cc %d pin %d ud %u mutable %d suspect %d chunk tid %016llx\n",
    s->procNumber, getThreadCurrent(s)->currentDepth,
    (unsigned long long)getThreadCurrent(s)->decheckState.bits,
    (void*)objptrToPointer(src, NULL), HM_HH_getDepth(srcHH), sw, sd,
    (int)HM_HH_getConcurrentPack(srcHH)->ccstate, (int)pinType(sh), unpinDepthOfH(sh),
    (unsigned long long)HM_getChunkOf(objptrToPointer(src, NULL))->decheckState.bits,
    (void*)objptrToPointer(dst, NULL), HM_HH_getDepth(dstHH), dw, dd,
    (int)HM_HH_getConcurrentPack(dstHH)->ccstate, (int)pinType(dh), unpinDepthOfH(dh),
    (int)isMutableH(s, dh), (int)ES_contains(NULL, dst),
    (unsigned long long)HM_getChunkOf(objptrToPointer(dst, NULL))->decheckState.bits);
  void *frames[40];
  int n = backtrace(frames, 40);
  backtrace_symbols_fd(frames, n, 2);
}
#endif

void Assignable_writeBarrier(
  GC_state s,
  objptr dst,
  objptr* field,
  objptr src)
{
  assert(isObjptr(dst));
  pointer dstp = objptrToPointer(dst, NULL);
  pointer srcp = objptrToPointer(src, NULL);

  assert (!hasFwdPtr(dstp));
  assert (!isObjptr(src) || !hasFwdPtr(srcp));

// #if ASSERT
//   // check that field is actually inside this object
//   GC_header header = getHeader(dstp);
//   GC_objectTypeTag tag;
//   uint16_t bytesNonObjptrs;
//   uint16_t numObjptrs;
//   bool hasIdentity;
//   splitHeader(s, header, &tag, &hasIdentity, &bytesNonObjptrs, &numObjptrs);
//   pointer objend = dstp;
//   if (!hasIdentity) {
//     DIE("write barrier: attempting to modify immutable object "FMTOBJPTR, dst);
//   }
//   if (NORMAL_TAG == tag) {
//     objend += bytesNonObjptrs + (numObjptrs * OBJPTR_SIZE);
//   }
//   else if (SEQUENCE_TAG == tag) {
//     size_t dataBytes = getSequenceLength(dstp) * (bytesNonObjptrs + (numObjptrs * OBJPTR_SIZE));
//     objend += alignWithExtra (s, dataBytes, GC_SEQUENCE_METADATA_SIZE);
//   }
//   else {
//     DIE("write barrier: cannot handle tag %u", tag);
//   }
//   pointer fieldp = (pointer)field;
//   ASSERTPRINT(
//     dstp <= fieldp && fieldp + OBJPTR_SIZE <= objend,
//     "write barrier: objptr field %p outside object "FMTOBJPTR" of size %zu",
//     (void*)field,
//     dst,
//     (size_t)(objend - dstp));
// #endif

  HM_HierarchicalHeap dstHH = HM_getLevelHead(HM_getChunkOf(dstp));

  objptr readVal = __atomic_load_n(field, __ATOMIC_ACQUIRE);
  if (dstHH->depth >= 1 && isObjptr(readVal) && s->wsQueueTop!=BOGUS_OBJPTR) {
    pointer currp = objptrToPointer(readVal, NULL);
    HM_HierarchicalHeap currHH = HM_getLevelHead(HM_getChunkOf(currp));
    /* Relaxed: any value written concurrently gives a sequentially
     * possible answer. */
    if (currHH->depth == dstHH->depth
        && __atomic_load_n(&(HM_HH_getConcurrentPack(currHH)->ccstate),
                           __ATOMIC_RELAXED) != CC_UNREG
        && !CC_isPointerMarked(currp))
    {
      HM_HH_addRootForCollector(s, currHH, currp);
    }
  }

  /* If src does not reference an object, then no need to check for
   * down-pointers. */
  if (!isObjptr(src)){
    return;
  }

  /* deque down-pointers are handled separately during collection. */
  if (dst == s->wsQueue) {
    return;
  }

  HM_HierarchicalHeap srcHH = HM_getLevelHead(HM_getChunkOf(srcp));
#if ASSERT && defined(DETECT_ENTANGLEMENT)
  if (srcHH == dstHH && dstHH->depth >= 1
      && getThreadCurrent(s)->currentDepth > dstHH->depth) { /* probe-tac (test only) */
    static int tacIn = 0;
    if (__atomic_fetch_add(&tacIn, 1, __ATOMIC_RELAXED) < 40)
      fprintf(stderr, "tac-internal: proc %u thread depth %u tid %016llx dst %p := src %p, heap depth %u, src chunk tid %016llx\n",
        s->procNumber, getThreadCurrent(s)->currentDepth,
        (unsigned long long)getThreadCurrent(s)->decheckState.bits, (void*)dstp, (void*)srcp,
        dstHH->depth, (unsigned long long)HM_getChunkOf(srcp)->decheckState.bits);
  }
#endif
  if (srcHH == dstHH) {
    /* internal pointers are always traced */
    return;
  }

  uint32_t dd = dstHH->depth;
#if ASSERT && defined(DETECT_ENTANGLEMENT)
  if (dd == 0) /* probe-tac (test only) */
    fprintf(stderr, "tac-global: proc %u dst %p (depth 0) := src %p depth %u\n",
      s->procNumber, (void*)dstp, (void*)srcp, srcHH->depth);
#endif
  bool src_de = decheck_opt_fast(s, srcp) || decheck(s, src);
  if (src_de) {
    bool dst_de = decheck_opt_fast(s, dstp) || decheck(s, dst);
    if (dst_de) {
      uint32_t sd = srcHH->depth;
      /* up pointer (snapshotted by the closure)
       * or internal (within a chain) pointer to a snapshotted heap
       */
      if(dd > sd ||
        ((__atomic_load_n(&(HM_HH_getConcurrentPack(srcHH)->ccstate),
                          __ATOMIC_RELAXED) != CC_UNREG) &&
        dd == sd))
      {
        return;
      }

      uint32_t unpinDepth = dd;
      bool success = pinObject(s, src, unpinDepth, PIN_DOWN);

      if (success || dd == unpinDepthOf(src))
      {
        struct HM_remembered remElem_ = {.object = src, .from = dst};
        HM_remembered remElem = &remElem_;

        HM_HierarchicalHeap shh = HM_HH_getHeapAtDepth(s, getThreadCurrent(s), sd);
        assert(NULL != shh);
        assert(HM_HH_getConcurrentPack(shh)->ccstate == CC_UNREG);

        HM_HH_rememberAtLevel(s, shh, remElem, false);
        LOG(LM_HH_PROMOTION, LL_INFO,
            "remembered downptr %" PRIu32 "->%" PRIu32 " from " FMTOBJPTR " to " FMTOBJPTR,
            dstHH->depth, srcHH->depth,
            dst, src);
      }

      if (dd > 0 && !ES_contains(NULL, dst)) {
#if ASSERT && defined(DETECT_ENTANGLEMENT)
        { static int tacSus = 0; /* probe-tac (test only) */
          if (__atomic_fetch_add(&tacSus, 1, __ATOMIC_RELAXED) < 40)
            fprintf(stderr, "tac-suspect: proc %u tid %016llx dst %p depth %u := src %p depth %u chunk tid %016llx\n",
              s->procNumber, (unsigned long long)getThreadCurrent(s)->decheckState.bits,
              (void*)dstp, dd, (void*)srcp, srcHH->depth,
              (unsigned long long)HM_getChunkOf(srcp)->decheckState.bits); }
#endif
        HM_HierarchicalHeap dhh = HM_HH_getHeapAtDepth(s, getThreadCurrent(s), dd);
        ES_add(s, HM_HH_getSuspects(dhh), dst);
      }
    }
    else if(dstHH->depth != 0) {
      s->cumulativeStatistics->numEntanglements++;

      LOCAL_USED_FOR_ASSERT objptr newsrc;
      newsrc = manage_entangled (s, src, HM_getChunkOf(dstp)->decheckState);
      // this better be true... otherwise everything is going to explode
      assert(newsrc == src);
    }

  } else {
#if ASSERT && defined(DETECT_ENTANGLEMENT)
    tacBarrier(s, dst, src, dstHH, srcHH); /* probe-tac (test only) */
#endif
    traverseAndCheck(s, &src, src, NULL);
  }

}

