/* Copyright (C) 2019-2021 Sam Westrick
 * Copyright (C) 1999-2017 Henry Cejtin, Matthew Fluet, Suresh
 *    Jagannathan, and Stephen Weeks.
 * Copyright (C) 1997-2000 NEC Research Institute.
 *
 * MLton is released under a HPND-style license.
 * See the file MLton-LICENSE for details.
 */

/* The entangled-read window.
 *
 * A reader that loads an object o from a field of an entanglement suspect
 * holds nothing that keeps o alive until its barrier has pinned o and
 * remembered it (make_entangled). If, in between, the owner of o's heap
 * overwrites the field and collects, the collection doesn't reach o and
 * frees o's chunk under the reader.
 *
 * So the barrier announces the window: it makes this processor's counter odd
 * and issues a full fence before it loads the field, and makes the counter
 * even again once o is pinned and remembered. A local collection, before it
 * walks the remembered sets, issues a full fence and waits for every other
 * processor whose counter is odd to leave its window
 * (Assignable_waitForEntangledReads). As in Dekker's algorithm, at least one
 * side sees the other: either the collection sees the reader inside the
 * window and waits, so that the reader's pin and entry are visible to the
 * walk; or the reader loads the field after the collection has started, and
 * as the collection runs on the owner's processor, the owner's stores are
 * done and the field holds what the collection traces.
 *
 * A concurrent collection waits the same way before it takes its heap's
 * remembered set (CC_collectWithRoots). It runs alongside the owner, but the
 * owner's stores made before the collection was registered happen before
 * its fence, and C11's rules for seq_cst fences hold with happens-before;
 * what the owner overwrites after the registration, the write barrier
 * records for the collection (its snapshot step).
 *
 * The counters live in one array shared by all processors, one cache line
 * apart (like the announcements in ebr.c). Only processor p writes counter p.
 */

#define ENTANGLED_READS_PADDING 16

static inline size_t *entangledReadsCounter(GC_state s, uint32_t p) {
  return &(s->entangledReads[ENTANGLED_READS_PADDING * p]);
}

/* A hint to the processor that this is a spin-wait loop. */
static inline void entangledReadsSpinPause(void) {
#if defined(__x86_64__) || defined(__i386__)
  __builtin_ia32_pause();
#elif defined(__aarch64__) || defined(__arm__)
  __asm__ __volatile__("yield");
#endif
}

void Assignable_initEntangledReads(GC_state s) {
  /* Aligned to the padding, so that no counter shares a cache line with
   * other data (128 bytes: Apple's line, two of x86-64's). */
  size_t bytes =
    s->numberOfProcs * ENTANGLED_READS_PADDING * sizeof(size_t);
  void *counters = NULL;
  if (0 != posix_memalign(&counters,
                          ENTANGLED_READS_PADDING * sizeof(size_t),
                          bytes))
    DIE("could not allocate the entangled-read counters");
  memset(counters, 0, bytes);
  s->entangledReads = (size_t *)counters;
}

void Assignable_waitForEntangledReads(GC_state s) {
  /* Pairs with the fence in enterEntangledRead: the stores that happen
   * before the collection (this processor's own; for a concurrent
   * collection, the owner's before the registration) are ordered before the
   * loads below. */
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  for (uint32_t p = 0; p < s->numberOfProcs; p++) {
    if (p == (uint32_t)s->procNumber)
      continue;
    size_t *counter = entangledReadsCounter(s, p);
    size_t seen = __atomic_load_n(counter, __ATOMIC_ACQUIRE);
    if (0 == seen % 2)
      continue;
    /* Processor p is inside an entangled read: wait until it leaves that
     * read (the counter moves on). A read never waits for a collection: in
     * its window it takes only short internal locks (a remembered set's
     * list, the block allocator's, a concurrent collection's stack) and
     * retries the pin's compare-and-swap, and no collection holds a lock
     * while it waits here. So the wait can't form a cycle. */
    size_t terminateCheckCounter = 0;
    while (__atomic_load_n(counter, __ATOMIC_ACQUIRE) == seen) {
      entangledReadsSpinPause();
      /* The reader may be descheduled (more threads than cores): yield now
       * and then, when the termination check runs. */
      GC_MayTerminateThreadRarely(s, &terminateCheckCounter);
      if (terminateCheckCounter == 0) sched_yield();
    }
  }
}

#ifdef DETECT_ENTANGLEMENT

static inline void enterEntangledRead(GC_state s) {
  size_t *counter = entangledReadsCounter(s, s->procNumber);
  size_t c = __atomic_load_n(counter, __ATOMIC_RELAXED);
  assert(0 == c % 2);
  /* A release store: a collector that stops waiting on reading this odd
   * value (Assignable_waitForEntangledReads stops on any change) must also
   * see the pin and the entry of this processor's previous read, which the
   * previous leave published. Under C11, a plain store would not carry the
   * previous leave's release. */
  __atomic_store_n(counter, c + 1, __ATOMIC_RELEASE);
  /* The fence: the odd counter is visible before the field is loaded. */
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

static inline void leaveEntangledRead(GC_state s) {
  size_t *counter = entangledReadsCounter(s, s->procNumber);
  size_t c = __atomic_load_n(counter, __ATOMIC_RELAXED);
  assert(1 == c % 2);
  /* The pin and the remembered entry are visible before the even counter. */
  __atomic_store_n(counter, c + 1, __ATOMIC_RELEASE);
}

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

  /* The window opens late here: src was taken from the field by a
   * compare-and-swap made before this call (the vibe codegens make it
   * themselves; the C codegen goes through Assignable_casObjptr, which opens
   * the window first). */
  enterEntangledRead(s);
  // HM_EBR_leaveQuiescentState(s);
  if (!decheck(s, src))
  {
    assert (isMutable(s, dstp));
    s->cumulativeStatistics->numEntanglements++;
    new_src = manage_entangled(s, src, getThreadCurrent(s)->decheckState);
    assert (isPinned(new_src));
  }
  // HM_EBR_enterQuiescentState(s);
  leaveEntangledRead(s);
  assert (!hasFwdPtr(objptrToPointer(new_src, NULL)));
  return new_src;
}

/* Assignable_decheckObjptr's check of src, read from a field of the suspect
 * dstp, for a caller already inside the window. */
static inline objptr decheckInWindow(GC_state s, pointer dstp, objptr src)
{
  (void)dstp;
  objptr new_src = src;
  if (isObjptr(src) && !decheck(s, src))
  {
    assert (isMutable(s, dstp));
    s->cumulativeStatistics->numEntanglements++;
    new_src = manage_entangled(s, src, getThreadCurrent(s)->decheckState);
    assert (isPinned(new_src));
  }
  return new_src;
}

/* A compare-and-swap of an objptr field (RefP_cas and ArrayP_cas in
 * c-chunk.h). A failed one takes the field's value just as a read does, so
 * it needs the window too, opened before the value is taken. The suspect bit
 * is still read after the compare-and-swap, as in Assignable_decheckObjptr.
 * So a failed compare-and-swap on a suspect's field opens the window, then
 * checks that the field still holds the value it returned, and tries again
 * if not. A failure checked this way is the same as one made at the check,
 * and the value it returns was in the field inside the window. (A retry that
 * succeeds returns x, which the caller already held.)
 *
 * The ML code takes a result equal to x as "the swap was done". The value a
 * failed swap found can be an older address of x's object: a local
 * collection has forwarded the object to x and has not yet written x back
 * into this field (markAndAdd), and the caller's entangled read through the
 * read barrier followed the forwarding pointer. manage_entangled follows the
 * same forwarding pointer and turns the value found into x, so returning its
 * result would report a swap that was not done. The field does hold x's
 * object, so swap again, inside the window, expecting the address the field
 * holds. That swap stands: the first phase writes x back with a
 * compare-and-swap (writeBackField), which leaves a field that changed. If
 * it fails too, the field changed meanwhile (the write-back, or another
 * task's store): look at the new value the same way; it was taken inside
 * the window. The result equals x only if a swap was done. Each extra swap
 * follows a change of the field by another thread; with no other writer
 * there are at most two, over the older address and then over x. The older
 * address's memory is not reused for another object meanwhile: the
 * collection retires the chunks it moved such objects out of through EBR
 * (retireChunk), the guarantee the read barrier relies on when it follows a
 * forwarding pointer. */
objptr Assignable_casObjptr(
  GC_state s,
  objptr dst,
  objptr *field,
  objptr x,
  objptr y)
{
  objptr res = __sync_val_compare_and_swap(field, x, y);
  if (res == x)
  {
    /* It succeeded: the caller already held x. Return x even when the check
     * gives another address: x can be an address the caller took without
     * the barrier managing it (the destination was not yet a suspect, or the
     * compiled fast path skipped the barrier), forwarded since. The check
     * follows the forwarding pointer, and its result would report the done
     * swap as refused. */
    (void)Assignable_decheckObjptr(s, dst, res);
    return x;
  }

  s->cumulativeStatistics->numDisentanglementChecks++;
  pointer dstp = objptrToPointer(dst, NULL);
  HM_HierarchicalHeap dstHH = HM_getLevelHead(HM_getChunkOf(dstp));
  if (!isObjptr(res) || HM_HH_getDepth(dstHH) == 0 || !ES_contains(NULL, dst))
  {
    return res;
  }

  enterEntangledRead(s);
  while (__atomic_load_n(field, __ATOMIC_ACQUIRE) != res)
  {
    res = __sync_val_compare_and_swap(field, x, y);
    if (res == x)
    {
      /* It succeeded this time; checked below as above. */
      break;
    }
  }

  objptr new_res = decheckInWindow(s, dstp, res);
  if (res == x)
  {
    /* A retry was done: return x, as above. */
    new_res = x;
  }
  else
  {
    /* Not done. If res is an older address of x's object, swap again. */
    objptr found = res;
    while (new_res == x)
    {
      objptr now = __sync_val_compare_and_swap(field, found, y);
      if (now == found)
        break;
      found = now;
      new_res = (found == x) ? x : decheckInWindow(s, dstp, found);
    }
  }
  leaveEntangledRead(s);
  assert (new_res == x || !isObjptr(new_res)
          || !hasFwdPtr(objptrToPointer(new_res, NULL)));
  return new_res;
}

objptr Assignable_readBarrier(
  GC_state s,
  objptr obj,
  objptr *field)
{
// can't rely on obj header becaues it may be forwarded.

  s->cumulativeStatistics->numDisentanglementChecks++;
  pointer objp = objptrToPointer(obj, NULL);
  HM_HierarchicalHeap objHH = HM_getLevelHead(HM_getChunkOf(objp));
  if (HM_HH_getDepth(objHH) == 0 || !ES_contains(NULL, obj))
  {
    return __atomic_load_n(field, __ATOMIC_ACQUIRE);
  }
  /* From the load until ptr is pinned and remembered, nothing else keeps it
   * alive: see "The entangled-read window" above. */
  enterEntangledRead(s);
  objptr ptr = __atomic_load_n(field, __ATOMIC_ACQUIRE);
  if (!isObjptr(ptr))
  {
    leaveEntangledRead(s);
    return ptr;
  }
  // HM_EBR_leaveQuiescentState(s);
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
  leaveEntangledRead(s);
  assert (!hasFwdPtr(objptrToPointer(ptr, NULL)));

  return ptr;
}

#else

objptr Assignable_decheckObjptr(GC_state s, objptr dst, objptr src) {
  (void) s;
  (void) dst;
  return src;
}

objptr Assignable_casObjptr(
  GC_state s,
  objptr dst,
  objptr *field,
  objptr x,
  objptr y) {
  (void)s;
  (void)dst;
  return __sync_val_compare_and_swap(field, x, y);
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

#ifdef DETECT_ENTANGLEMENT
  /* The snapshot step below dereferences the value being overwritten (its
   * chunk, its heap, its header). If dst is an entanglement suspect, that
   * value can be an object of another task's heap that nothing else keeps
   * alive (the issue of the entangled-read window: the owner overwrites the
   * field and collects), so the load and the dereference run inside the
   * window, as a read barrier's would. Nothing in the window waits for a
   * collection: HM_HH_addRootForCollector takes only short locks (its
   * collection's stack, the block allocator's), and no collection holds
   * any lock while it waits for readers. */
  bool inWindow =
    dstHH->depth >= 1
    && s->wsQueueTop != BOGUS_OBJPTR
    && ES_contains(NULL, dst);
  if (inWindow)
    enterEntangledRead(s);
#endif

  objptr readVal = __atomic_load_n(field, __ATOMIC_ACQUIRE);
  if (dstHH->depth >= 1 && isObjptr(readVal) && s->wsQueueTop!=BOGUS_OBJPTR) {
    pointer currp = objptrToPointer(readVal, NULL);
    HM_HierarchicalHeap currHH = HM_getLevelHead(HM_getChunkOf(currp));
    if (currHH->depth == dstHH->depth
        && HM_HH_getConcurrentPack(currHH)->ccstate != CC_UNREG
        && !CC_isPointerMarked(currp))
    {
      HM_HH_addRootForCollector(s, currHH, currp);
    }
  }

#ifdef DETECT_ENTANGLEMENT
  if (inWindow)
    leaveEntangledRead(s);
#endif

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
  if (srcHH == dstHH) {
    /* internal pointers are always traced */
    return;
  }

  uint32_t dd = dstHH->depth;
  bool src_de = decheck_opt_fast(s, srcp) || decheck(s, src);
  if (src_de) {
    bool dst_de = decheck_opt_fast(s, dstp) || decheck(s, dst);
    if (dst_de) {
      uint32_t sd = srcHH->depth;
      /* up pointer (snapshotted by the closure)
       * or internal (within a chain) pointer to a snapshotted heap
       */
      if(dd > sd ||
        ((HM_HH_getConcurrentPack(srcHH)->ccstate != CC_UNREG) &&
        dd == sd))
      {
        return;
      }

      /* A store between two depth-0 heaps (dd <= sd here, so sd == 0 means
       * dd == 0) before the scheduler boots: no pin, no entry. Collections
       * of a root heap scan the other depth-0 heaps they reach in place, so
       * they find this pointer anyway; an entry would be kept in the current
       * thread's heap, which need not hold src, and would go stale when the
       * heap that holds src is collected. No depth-0 heap made before the
       * boot changes depth later, and depth 0 is not collected after it. */
      if (0 == sd && !Proc_isInitialized(s)) {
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

      if (dd > 0 && !ES_containsAtomic(dst)) {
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
    /* src isn't ordered with this thread. If this thread got it through an
     * entangled read, that read pinned it, and what it reaches, no deeper
     * than the LCA of its allocator and this thread (manage_entangled). If
     * it got src another way, the pin should still be no deeper than that
     * LCA; that is argued from the code, not tested. Check it. */
    uint32_t requiredUnpinDepth = (uint32_t)lcaHeapDepth(
      getThreadCurrent(s)->decheckState,
      HM_getChunkOf(srcp)->decheckState);
    traverseAndCheck(s, &src, src, &requiredUnpinDepth);
#endif
  }

}

/* The write barrier, then the store of src into field, as a release store.
 * The compiled code calls this for a barriered update of an objptr field
 * (ssa2-to-rssa.fun), in place of the barrier followed by its own plain
 * store. The barrier sets dst's suspect bit (ES_add's __sync_fetch_and_or,
 * a full barrier), or finds it set by another thread (ES_containsAtomic, a
 * relaxed load, then coherence); the release store keeps either before the
 * store of src, on the processor and in the C11 model. The read barrier's
 * fast path loads the field with an acquire load (CPointer_loadObjptrAcquire),
 * then tests the bit: if it reads src, it then sees the bit and takes the
 * read barrier. (In C11 terms that holds with the reader's header load taken
 * as a relaxed load; in the compiled code it is a plain load, as the
 * runtime's other tests of the bit are, so the pair is still formally racy
 * when the reader gets the old field.) On x86-64 the release store is a
 * plain mov; on arm64 an stlr. A compare-and-swap calls
 * Assignable_writeBarrier instead, then stores with the swap itself
 * (__sync_val_compare_and_swap, a full barrier), which orders the bit before
 * the store as this release store does.
 */
void Assignable_writeBarrierStore(
  GC_state s,
  objptr dst,
  objptr* field,
  objptr src)
{
  Assignable_writeBarrier(s, dst, field, src);
  __atomic_store_n(field, src, __ATOMIC_RELEASE);
}

