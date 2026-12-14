/**
 * @file concurrent-collection.c
 *
 * @author Jatin Arora
 *
 * @brief
 * Implementation of the concurrent collection interface
 */
#include "concurrent-collection.h"



#if (defined (MLTON_GC_INTERNAL_BASIS))

void GC_updateObjectHeader(
  __attribute__((unused)) GC_state s,
  pointer p,
  GC_header newHeader)
{
  while (TRUE) {
    GC_header oldHeader = getHeader(p);
    GC_header desired = (oldHeader & MARK_MASK) | newHeader;
    if (__sync_bool_compare_and_swap(getHeaderp(p), oldHeader, desired)) {
      assert((oldHeader & MARK_MASK) == (desired & MARK_MASK));
      return;
    }
  }
}

#endif



#if (defined (MLTON_GC_INTERNAL_FUNCS))
#define casCC(F, O, N) ((__sync_val_compare_and_swap(F, O, N)))

// void forwardPtrChunk (GC_state s, objptr *opp, void* rawArgs);
void saveChunk(HM_chunk chunk, ConcurrentCollectArgs* args);

#define ASSERT2 0


enum CC_freedChunkType {
  CC_FREED_REMSET_CHUNK,
  CC_FREED_STACK_CHUNK,
  CC_FREED_NORMAL_CHUNK
};

static const char* CC_freedChunkTypeToString[] = {
  "CC_FREED_REMSET_CHUNK",
  "CC_FREED_STACK_CHUNK",
  "CC_FREED_NORMAL_CHUNK"
};

struct CC_chunkInfo {
  uint32_t initialDepth;
  uint32_t finalDepth;
  int32_t procNum;
  enum CC_freedChunkType freedType;
};


void CC_writeFreeChunkInfo(
  __attribute__((unused)) GC_state s,
  char* infoBuffer,
  size_t bufferLen,
  void* env)
{
  struct CC_chunkInfo *info = env;

  snprintf(infoBuffer, bufferLen,
    "freed %s by CC at depth [%u,%u] by proc %d",
    CC_freedChunkTypeToString[info->freedType],
    info->initialDepth,
    info->finalDepth,
    info->procNum);
}


/* probe-cc-join: TEST ONLY, not for merging (fork PR 70). Forces the
 * join path where a parent whose registration was skipped still has a
 * rootList and gets CC_DONE (promoteChunks), so a write barrier pushes onto
 * a list no CC reads. Off unless MPL_CCJ_DEPTH=D is set (D = 0: count only):
 *  - D >= 1: every HM_HH_registerCont skips (after its CC_initStack, as the
 *    policy does), except the first one at depth D+1, which registers;
 *  - that CC waits before its CC_DONE until a push onto a join parent's
 *    list (MPL_CCJ_WANT=other: from a processor other than the joiner's),
 *    or MPL_CCJ_HOLD_MS (default 3000) pass;
 *  - MPL_CCJ_UAF=1: that other-processor push, after its NULL test, waits
 *    until mergeCompletedCCs has freed the list (or the same timeout).
 * Prints its counts to stderr at exit. */
enum { CCJ_SKIP, CCJ_FORCED, CCJ_JOIN, CCJ_PUSH, CCJ_OTHER, CCJ_FREE,
       CCJ_TIMEOUT, CCJ_UAFWAIT, CCJ_N };
static long ccj_n[CCJ_N];
static int ccj_state = 0;  /* 0 unread, 1 reading, 2 off, 3 on */
static uint32_t ccj_depth = 0;
static long ccj_hold_ms = 3000;
static bool ccj_want_other = FALSE;
static bool ccj_uaf = FALSE;
static int ccj_forced = 0;
static void *ccj_held = NULL;        /* heap of the forced CC */
static void *ccj_parent = NULL;      /* parent's ConcurrentPackage */
static int32_t ccj_joiner = -1;
static int ccj_freed = 0;
static int ccj_uaf_taken = 0;

static void ccj_count(int i) { __atomic_fetch_add(&ccj_n[i], 1, __ATOMIC_SEQ_CST); }
static long ccj_get(int i) { return __atomic_load_n(&ccj_n[i], __ATOMIC_SEQ_CST); }

static long ccj_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void ccj_report(void) {
  fprintf(stderr,
    "ccj-probe: depth %u want %s uaf %d skipped %ld forced %ld joins %ld "
    "pushes %ld other %ld freed %ld timeouts %ld uafwaits %ld\n",
    ccj_depth, ccj_want_other ? "other" : "same", (int)ccj_uaf,
    ccj_get(CCJ_SKIP), ccj_get(CCJ_FORCED), ccj_get(CCJ_JOIN),
    ccj_get(CCJ_PUSH), ccj_get(CCJ_OTHER), ccj_get(CCJ_FREE),
    ccj_get(CCJ_TIMEOUT), ccj_get(CCJ_UAFWAIT));
}

static bool ccj_enabled(void) {
  int st = __atomic_load_n(&ccj_state, __ATOMIC_SEQ_CST);
  if (st == 0) {
    int expect = 0;
    if (__atomic_compare_exchange_n(&ccj_state, &expect, 1, FALSE,
                                    __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
      const char *d = getenv("MPL_CCJ_DEPTH");
      const char *h = getenv("MPL_CCJ_HOLD_MS");
      const char *w = getenv("MPL_CCJ_WANT");
      const char *u = getenv("MPL_CCJ_UAF");
      ccj_depth = d ? (uint32_t)atoi(d) : 0;
      if (h) ccj_hold_ms = atol(h);
      ccj_want_other = (w != NULL && 0 == strcmp(w, "other"));
      ccj_uaf = (u != NULL && 0 == strcmp(u, "1"));
      st = (d != NULL) ? 3 : 2;
      if (st == 3) atexit(ccj_report);
      __atomic_store_n(&ccj_state, st, __ATOMIC_SEQ_CST);
    }
  }
  while (st < 2) st = __atomic_load_n(&ccj_state, __ATOMIC_SEQ_CST);
  return st == 3;
}

/* registerCont: -1 skip, 1 register, 0 the policy decides. */
static int ccj_force(uint32_t depth) {
  if (!ccj_enabled() || ccj_depth == 0) return 0;
  int expect = 0;
  if (depth == ccj_depth + 1
      && __atomic_compare_exchange_n(&ccj_forced, &expect, 1, FALSE,
                                     __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
    return 1;
  return -1;
}

static void ccj_on_register(void *heap, int force) {
  if (force > 0) {
    __atomic_store_n(&ccj_held, heap, __ATOMIC_SEQ_CST);
    ccj_count(CCJ_FORCED);
  }
}

static void ccj_on_skip(void) {
  if (ccj_enabled()) ccj_count(CCJ_SKIP);
}

/* promoteChunks, outstanding-CC branch: parent just got CC_DONE. */
static void ccj_on_join(GC_state s, ConcurrentPackage cp) {
  if (!ccj_enabled() || NULL == cp->rootList) return;
  __atomic_store_n(&ccj_joiner, s->procNumber, __ATOMIC_SEQ_CST);
  __atomic_store_n(&ccj_parent, (void*)cp, __ATOMIC_SEQ_CST);
  ccj_count(CCJ_JOIN);
}

/* Is cp's list one that no CC will read: CC_DONE, never closed? */
static bool ccj_orphan(ConcurrentPackage cp) {
  return __atomic_load_n(&(cp->ccstate), __ATOMIC_SEQ_CST) == CC_DONE
    && NULL != cp->rootList
    && !cp->rootList->allClosed;
}

/* CC_addToStack, after its NULL test. noinline: the caller rereads rootList. */
static __attribute__((noinline)) void ccj_on_push(GC_state s, ConcurrentPackage cp) {
  if (!ccj_enabled() || !ccj_orphan(cp)) return;
  ccj_count(CCJ_PUSH);
  if ((void*)cp != __atomic_load_n(&ccj_parent, __ATOMIC_SEQ_CST)
      || s->procNumber == __atomic_load_n(&ccj_joiner, __ATOMIC_SEQ_CST))
    return;
  ccj_count(CCJ_OTHER);
  int expect = 0;
  if (!ccj_uaf
      || !__atomic_compare_exchange_n(&ccj_uaf_taken, &expect, 1, FALSE,
                                      __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
    return;
  ccj_count(CCJ_UAFWAIT);
  long t0 = ccj_ms();
  while (!__atomic_load_n(&ccj_freed, __ATOMIC_SEQ_CST)
         && ccj_ms() - t0 < ccj_hold_ms)
    sched_yield();
  fprintf(stderr, "ccj-probe: uaf push resumes, list freed %d\n",
          __atomic_load_n(&ccj_freed, __ATOMIC_SEQ_CST));
}

/* mergeCompletedCCs, before CC_freeStack(completed). */
static void ccj_on_free(ConcurrentPackage cp) {
  if (!ccj_enabled()) return;
  if (ccj_orphan(cp)) ccj_count(CCJ_FREE);
  if ((void*)cp == __atomic_load_n(&ccj_parent, __ATOMIC_SEQ_CST)) {
    __atomic_store_n(&ccj_parent, NULL, __ATOMIC_SEQ_CST);
    __atomic_store_n(&ccj_freed, 1, __ATOMIC_SEQ_CST);
  }
}

/* CC_collectAtRoot, before CC_DONE: hold the forced CC open. */
static void ccj_hold(void *heap) {
  if (!ccj_enabled() || heap != __atomic_load_n(&ccj_held, __ATOMIC_SEQ_CST))
    return;
  long t0 = ccj_ms();
  while (ccj_get(ccj_want_other ? CCJ_OTHER : CCJ_PUSH) == 0) {
    if (ccj_ms() - t0 >= ccj_hold_ms) { ccj_count(CCJ_TIMEOUT); break; }
    sched_yield();
  }
  __atomic_store_n(&ccj_held, NULL, __ATOMIC_SEQ_CST);
}
/* end probe-cc-join */

void CC_initStack(GC_state s, ConcurrentPackage cp) {
  // don't re-initialize
  if(cp->rootList!=NULL) {
    /* a closed list would refuse the barrier's pushes: roots lost */
    if (__atomic_load_n(&(cp->rootList->allClosed), __ATOMIC_RELAXED))
      DIE("CC_initStack: the heap's root list is closed");
    return;
  }

  CC_stack* temp  = (struct CC_stack*) malloc(sizeof(struct CC_stack));
  CC_stack_init(s, temp);
  cp->rootList = temp;
}

void CC_addToStack (GC_state s, ConcurrentPackage cp, pointer p) {
  /* one read: CC_retireStack may set it to NULL meanwhile */
  CC_stack* list = __atomic_load_n(&(cp->rootList), __ATOMIC_RELAXED);
  if(list==NULL) {
    // Its NULL because we won't collect this heap. so no need to snapshot
    return;
    // LOG(LM_HH_COLLECTION, LL_FORCE, "Concurrent Stack is not initialised\n");
    // CC_initStack(cp);
  }
  ccj_on_push(s, cp); /* probe-cc-join */
  CC_stack_push(s, list, (void*)p);
}

void CC_clearStack(GC_state s, ConcurrentPackage cp) {
  if(cp->rootList!=NULL) {
    CC_stack_clear(s, cp->rootList);
  }
}

/* For heaps no barrier pushes to (CC_UNREG). */
void CC_freeStack(GC_state s, ConcurrentPackage cp) {
  if(cp->rootList!=NULL) {
    CC_stack_free(s, cp->rootList);
    free(cp->rootList);
    cp->rootList = NULL;
  }
}

/* For a CC_DONE heap: a barrier on another processor (an entangled write)
 * may still push to its list. Closed, so the push is refused; freed through
 * the heap records' EBR, which covers that barrier. */
void CC_retireStack(GC_state s, ConcurrentPackage cp) {
  CC_stack* list = cp->rootList;
  if (list != NULL) {
    CC_stack_close_and_clear(s, list);
    __atomic_store_n(&(cp->rootList), NULL, __ATOMIC_RELAXED);
    HH_EBR_retireStack(s, list);
  }
}

bool CC_closeStack(ConcurrentPackage cp, HM_chunkList removed) {
  return CC_stack_try_close(cp->rootList, removed);
}

bool CC_isPointerMarked (pointer p) {
  return ((MARK_MASK & getHeader (p)) == MARK_MASK);
}

bool chunkIsInList(HM_chunk chunk, HM_chunkList list) {
  for (HM_chunk cursor = list->firstChunk;
       cursor != NULL;
       cursor = cursor->nextChunk)
  {
    if (cursor == chunk)
      return TRUE;
  }
  return FALSE;
}

bool isChunkInFromSpace(HM_chunk chunk, ConcurrentCollectArgs* args) {
  return chunk->tmpHeap == args->fromHead;
}

bool isChunkInToSpace(HM_chunk chunk, ConcurrentCollectArgs* args) {
  return chunk->tmpHeap == args->toHead;
}

// JATIN_NOTE: this function should be called only for in scope objects.
// for out of scope objects the assertion and sanctity of *p is uncertain
// This is because of local collection. In general, CC assumes that the access to chunk level info
// about p is safe since it does not depend on (*p). Once it is established that p is in scope,
// we can call getTransitivePtr on it.
// Only after the transitive pointer is reached can we begin to inspect
// (*p). Otherwise, all bets are off because of races
pointer getTransitivePtr(pointer p, ConcurrentCollectArgs* args) {
  objptr op;

  assert(isChunkInFromSpace(HM_getChunkOf(p), args) ||
          isChunkInToSpace(HM_getChunkOf(p), args));

  assert(!hasFwdPtr(p));

  while (hasFwdPtr(p)) {
    fprintf(stderr,
      "getTransitivePtr: "FMTPTR" has forwarding ptr",
      (uintptr_t)p);

    HM_chunk chunk = HM_getChunkOf(p);
    if(chunk->tmpHeap == args->fromHead){
      saveChunk(chunk, args);
    }
    op = getFwdPtr(p);
    p = objptrToPointer(op, NULL);
  }
  return p;
}

void markObj(pointer p) {
  __sync_fetch_and_xor(getHeaderp(p), MARK_MASK);
  // GC_header* headerp = getHeaderp(p);
  // GC_header header = *headerp;
  // header ^= MARK_MASK;
  // *headerp = header;
}

/* Record that this collection marked op, so that it is unmarked at the end. */
static inline void rememberMarked(
  GC_state s, ConcurrentCollectArgs* args, objptr op)
{
  HM_storeInChunkListWithPurpose(
    s, &(args->markedObjects), &op, sizeof(objptr), BLOCK_FOR_GC_WORKLIST);
}

// This function is exactly the same as in chunk.c.
// The only difference is, it doesn't NULL the levelHead of the unlinking chunk.
// TODO: replace with HM_unlinkChunkPreserveLevelHead (see chunk.c)
void CC_HM_unlinkChunk(HM_chunkList list, HM_chunk chunk) {
  // assert(chunkIsInList(chunk, list));

  if (NULL == chunk->prevChunk) {
    assert(list->firstChunk == chunk);
    list->firstChunk = chunk->nextChunk;
  } else {
    assert(list->firstChunk != chunk);
    chunk->prevChunk->nextChunk = chunk->nextChunk;
  }

  if (NULL == chunk->nextChunk) {
    assert(list->lastChunk == chunk);
    list->lastChunk = chunk->prevChunk;
  } else {
    assert(list->lastChunk != chunk);
    chunk->nextChunk->prevChunk = chunk->prevChunk;
  }

  list->size -= HM_getChunkSize(chunk);
  list->usedSize -= HM_getChunkUsedSize(chunk);

  chunk->prevChunk = NULL;
  chunk->nextChunk = NULL;
}

void saveChunk(HM_chunk chunk, ConcurrentCollectArgs* args) {
  CC_HM_unlinkChunk(args->origList, chunk);
  HM_appendChunk(args->repList, chunk);

  assert(chunk->tmpHeap == args->fromHead);
  chunk->tmpHeap = args->toHead;

  HM_assertChunkListInvariants(args->origList);
  HM_assertChunkListInvariants(args->repList);
}

bool saveNoForward(
  __attribute__((unused)) GC_state s,
  pointer p,
  void* rawArgs)
{
  ConcurrentCollectArgs* args = (ConcurrentCollectArgs*)rawArgs;

  HM_chunk cand_chunk = HM_getChunkOf(p);
  bool chunkSaved = isChunkInToSpace(cand_chunk, args);
  bool chunkOrig  = (chunkSaved)?TRUE:isChunkInFromSpace(cand_chunk, args);

  if(chunkOrig && !chunkSaved) {
    assert(isChunkInFromSpace(cand_chunk, args));
    assert(getTransitivePtr(p, rawArgs) == p);
    saveChunk(cand_chunk, args);
  }

  bool result = (chunkSaved || chunkOrig);

  assert((!result) || isChunkInToSpace(cand_chunk, args));
  return result;
}

#if 0
void markAndScan(GC_state s, pointer p, void* rawArgs) {
  ConcurrentCollectArgs* args = (ConcurrentCollectArgs*)rawArgs;

  if(!CC_isPointerMarked(p)) {
    markObj(p);
    args->bytesSaved += sizeofObject(s, p);
    assert(CC_isPointerMarked(p));

    struct GC_foreachObjptrClosure forwardPtrClosure =
    {.fun = forwardPtrChunk, .env = rawArgs};

    foreachObjptrInObject(s, p, &trueObjptrPredicateClosure,
            &forwardPtrClosure, FALSE);
  }
}
#endif

// some debugging functions
void printObjPtrInScopeFunction(
  __attribute__((unused)) GC_state s,
  objptr* opp,
  void* rawArgs)
{
  objptr op = *opp;
  assert(isObjptr(op));
  pointer p = objptrToPointer (op, NULL);
  if (isChunkInFromSpace(HM_getChunkOf(p), rawArgs)
     && !isChunkInToSpace(HM_getChunkOf(p), rawArgs)) {
    printf("%p \n", (void *) *opp);
  }
}

void printObjPtrFunction(
  __attribute__((unused)) GC_state s,
  objptr* opp,
  __attribute__((unused)) void* rawArgs)
{
  printf("\t %p", (void*) *opp);
}

void printDownPtrs(
  __attribute__((unused)) GC_state s,
  objptr dst,
  objptr* field,
  objptr src,
  __attribute__((unused)) void* rawArgs)
{
  printf("(%p, %p, %p) ", (void*)dst, (void*)field, (void*)src);
}

void printChunkListSize(HM_chunkList list) {
  printf("sizes: ");
  for(HM_chunk chunk = list->firstChunk; chunk!=NULL; chunk = chunk->nextChunk) {
    printf("%zu ", HM_getChunkSize(chunk));
  }
  printf("\n");
}

bool isChunkInList(HM_chunk chunk, HM_chunkList list) {
  for(HM_chunk c = list->firstChunk; c!=NULL; c=c->nextChunk) {
    if(c == chunk)
      return TRUE;
  }
  return FALSE;
}

void tryMarkAndAddToWorkList(
  GC_state s,
  __attribute__((unused)) objptr *opp,
  objptr op,
  void* rawArgs)
{
  ConcurrentCollectArgs* args = (ConcurrentCollectArgs*)rawArgs;
  assert(isObjptr(op));
  pointer p = objptrToPointer (op, NULL);

  bool isInScope = saveNoForward(s, p, rawArgs);

  if (!isInScope)
    return;

  if (!CC_isPointerMarked(p)) {
    markObj(p);
    rememberMarked(s, args, op);
    args->bytesSaved += sizeofObject(s, p);
    args->numObjectsMarked++;
    assert(CC_isPointerMarked(p));
    CC_workList_push(s, &(args->worklist), op);
  }
}

void markLoop(GC_state s, ConcurrentCollectArgs* args) {
  struct GC_foreachObjptrClosure markAddClosure =
    {.fun = tryMarkAndAddToWorkList, .env = (void*)args};

  CC_workList worklist = &(args->worklist);

  objptr* current = CC_workList_pop(s, worklist);
  while (NULL != current) {
    callIfIsObjptr(s, &markAddClosure, current);
    current = CC_workList_pop(s, worklist);
  }

  assert(CC_workList_isEmpty(s, worklist));
}

void tryMarkAndMarkLoop(GC_state s, objptr *opp, objptr op, void* rawArgs) {
  tryMarkAndAddToWorkList(s, opp, op, rawArgs);
  markLoop(s, rawArgs);
}

#if 0
void forwardPtrChunk (GC_state s, objptr *opp, void* rawArgs) {
  objptr op = *opp;
  assert(isObjptr(op));
  pointer p = objptrToPointer (op, NULL);

  // SAM_NOTE: can just remove this???
  if (isChunkInFromSpace(HM_getChunkOf(p), rawArgs)
     || isChunkInToSpace(HM_getChunkOf(p), rawArgs)) {
    p = getTransitivePtr(p, rawArgs);
  }

  bool saved = saveNoForward(s, p, rawArgs);

  if(saved) {
    markAndScan(s, p, rawArgs);
  }
}
#endif

void forwardPinned(GC_state s, HM_remembered remElem, void* rawArgs) {
  objptr src = remElem->object;
  tryMarkAndMarkLoop(s, &src, src, rawArgs);
  if (remElem->from != BOGUS_OBJPTR) {
    tryMarkAndMarkLoop(s, &(remElem->from), remElem->from, rawArgs);
  }

#if 0
#if ASSERT
  HM_chunk fromChunk = HM_getChunkOf(objptrToPointer(remElem->from, NULL));
  HM_chunk objChunk = HM_getChunkOf(objptrToPointer(remElem->object, NULL));
  assert(!isChunkInFromSpace(fromChunk, rawArgs));
  assert(!isChunkInToSpace(fromChunk, rawArgs));
  assert(
    HM_HH_getDepth(HM_getLevelHead(fromChunk))
    <=
    HM_HH_getDepth(HM_getLevelHead(objChunk))
  );
#endif
#endif

  // the runtime needs dst to be saved in case it is in the scope of collection.
  // can potentially remove the downPointer, but there are some race issues with the write Barrier
  // forwardPtrChunk(s, &dst, rawArgs);
}

// void checkRemEntry(
//   __attribute__((unused)) GC_state s,
//   ARG_USED_FOR_ASSERT HM_remembered remElem,
//   ARG_USED_FOR_ASSERT void* rawArgs)
// {
// #if ASSERT
//   ConcurrentCollectArgs *args = (ConcurrentCollectArgs*)rawArgs;
//   assert(
//     isChunkInList(
//       HM_getChunkOf(objptrToPointer(remElem->object, NULL)),
//       args->origList)
//   );
// #endif
// }

// This function does more than forwardPtrChunk.
// It scans the object pointed by the pointer even if its not in scope.
// Recursively however it only calls forwardPtrChunk and not itself
void forceForward(GC_state s, objptr *opp, void* rawArgs) {
  ConcurrentCollectArgs *args = (ConcurrentCollectArgs*)rawArgs;
  objptr op = *opp;
  pointer p = objptrToPointer(op, NULL);

  if (!isObjptr(op)) {
    return;
  }

  assert(isObjptr(op));

  bool saved = saveNoForward(s, p, rawArgs);

  if(saved && !CC_isPointerMarked(p)) {
    assert(getTransitivePtr(p, rawArgs) == p);
    markObj(p);
    rememberMarked(s, args, op);
    assert(CC_isPointerMarked(p));
    args->bytesSaved += sizeofObject(s, p);
    args->numObjectsMarked++;
  }

  CC_workList_push(s, &(args->worklist), op);
  markLoop(s, rawArgs);
}

void ensureCallSanity(
  __attribute__((unused)) GC_state s,
  ARG_USED_FOR_ASSERT HM_HierarchicalHeap targetHH,
  ARG_USED_FOR_ASSERT ConcurrentPackage args)
{
  assert(targetHH!=NULL);
  assert(args!=NULL);
  assert(args->snapLeft!=BOGUS_OBJPTR);
  assert(args->snapRight!=BOGUS_OBJPTR);
}


bool checkLocalScheduler (GC_state s) {
  return !( NONE == s->controls->collectionType ||
           s->wsQueueTop == BOGUS_OBJPTR ||
           s->wsQueueBot == BOGUS_OBJPTR
         );
}

HM_HierarchicalHeap findHeap (GC_thread thread, uint32_t depth) {

  HM_HierarchicalHeap currentHeap = thread->hierarchicalHeap;
  while(currentHeap!=NULL && HM_HH_getDepth (currentHeap) != depth) {
    currentHeap = currentHeap->nextAncestor;
  }

  if(currentHeap==NULL)
    return NULL;

  assert(HM_HH_getDepth(currentHeap) == depth);
  return currentHeap;
}

bool readyforCollection(ConcurrentPackage cp) {
  bool ready =  (cp != NULL && cp->ccstate == CC_REG);
  if (ready) {
    assert(cp->rootList!=NULL);
    assert(cp->snapLeft != BOGUS_OBJPTR);
    assert(cp->snapRight != BOGUS_OBJPTR);
    assert(cp->stack != BOGUS_OBJPTR);
  }
  return ready;
}

// returns true if claim succeeds
bool claimHeap(HM_HierarchicalHeap heap) {
  if (heap == NULL) {
    return FALSE;
  }

  ConcurrentPackage cp = HM_HH_getConcurrentPack(heap);
  if(!readyforCollection(cp)) {
    return FALSE;
  }
  else if (casCC (&(cp->ccstate), CC_REG, CC_COLLECTING) != CC_REG) {
    printf("\t %s\n", "returning because someone else claimed collection");
    return FALSE;
  }
  assert(HM_HH_getConcurrentPack(heap)->ccstate == CC_COLLECTING);
  return TRUE;
}

void CC_collectAtRoot(GC_state s, pointer threadp, pointer hhp) {
  GC_thread thread = threadObjptrToStruct(s, pointerToObjptr(threadp, NULL));
  HM_HierarchicalHeap heap = (HM_HierarchicalHeap)hhp;

  if (!checkLocalScheduler(s) || thread->currentDepth<=0) {
    return;
  }

  if (!claimHeap(heap)) {
    return;
  }

  // for exiting even if CC is going on.
  assert(NULL == s->currentCCTargetHH);
  s->currentCCTargetHH = heap;
  // assert(!s->amInCC);
  // s->amInCC = TRUE;

#if ASSERT
  for (int other = 0; other < (int)s->numberOfProcs; other++) {
    if (other != s->procNumber)
      assert(heap != s->procStates[other].currentCCTargetHH);
  }
#endif

  size_t beforeSize = HM_getChunkListSize(HM_HH_getChunkList(heap));
  size_t live = 0;
  size_t numObjectsMarked = 0;
  CC_collectWithRoots(s, heap, thread, &live, &numObjectsMarked);
  size_t afterSize = HM_getChunkListSize(HM_HH_getChunkList(heap));

  size_t diff = beforeSize > afterSize ? beforeSize - afterSize : 0;

  LOG(LM_CC_COLLECTION, LL_INFO,
    "finished at depth %u. before: %zu after: %zu (-%.01lf%%) live: %zu (%.01lf%% fragmented) objects: %zu",
    heap->depth,
    beforeSize,
    afterSize,
    100.0 * ((double)diff / (double)beforeSize),
    live,
    100.0 * (1.0 - (double)live / (double)afterSize),
    numObjectsMarked);

  ccj_hold(heap); /* probe-cc-join */
  // HM_HH_getConcurrentPack(heap)->ccstate = CC_UNREG;
  __atomic_store_n(&(HM_HH_getConcurrentPack(heap)->ccstate), CC_DONE, __ATOMIC_SEQ_CST);
  // s->amInCC = FALSE;
  s->currentCCTargetHH = NULL;
}

uint32_t minPrivateLevel(GC_state s) {
  uint64_t topval = *(uint64_t*)objptrToPointer(s->wsQueueTop, NULL);
  uint32_t shallowestPrivateLevel = UNPACK_IDX(topval);
  uint32_t level = (shallowestPrivateLevel>0)?(shallowestPrivateLevel-1):0;
  return level;
}

void CC_collectAtPublicLevel(GC_state s, GC_thread thread, uint32_t depth) {
  checkLocalScheduler(s);
  if (thread->currentDepth <= 1
    || depth <= 0
    || depth >= thread->currentDepth
    // Don't collect heaps that are private
    || depth > minPrivateLevel(s)
    ) {
    return;
  }

  HM_HierarchicalHeap heap = findHeap(thread, depth);
  if(!claimHeap(heap)){
    return;
  }

  // collect only if the heap is above a threshold size
  if (HM_getChunkListSize(&(heap->chunkList)) >= 2 * HM_BLOCK_SIZE) {
    assert(getThreadCurrent(s) == thread);
    CC_collectWithRoots(s, heap, thread, NULL, NULL);
  }

  // Mark that collection is complete
  __atomic_store_n(&(HM_HH_getConcurrentPack(heap)->ccstate), CC_DONE, __ATOMIC_SEQ_CST);
  // HM_HH_getConcurrentPack(heap)->ccstate = CC_UNREG;
}

/* ========================================================================= */

struct CC_tryUnpinOrKeepPinnedArgs {
  HM_remSet newRemSet;
  HM_HierarchicalHeap tgtHeap;

  void* fromSpaceMarker;
  void* toSpaceMarker;
};

void CC_tryUnpinOrKeepPinned(
    GC_state s,
    HM_remembered remElem,
    void *rawArgs)
{
  struct CC_tryUnpinOrKeepPinnedArgs* args =
    (struct CC_tryUnpinOrKeepPinnedArgs *)rawArgs;
  HM_chunk chunk = HM_getChunkOf(objptrToPointer(remElem->object, NULL));

#if ASSERT
  assert(isPinned(remElem->object));
  assert(chunk->tmpHeap != args->toSpaceMarker);
#endif

#if 0
  if (chunk->tmpHeap != args->fromSpaceMarker)
  {
    /** outside scope of CC. must be entangled? just keep it remembered and
      * move on.
      */
    assert(s->controls->manageEntanglement);
    HM_remember(s, args->newRemSet, remElem, false);
    return;
  }
#endif

  if (chunk->tmpHeap != args->fromSpaceMarker) {
    /** It's possible to have a remset entry for an object elsewhere in the
      * chain. (When adding an remset entry for object at ancestor, this
      * object might live in the chain rather than the primary heap. Recall,
      * all remset entries are redirected to the primary heap. When CC is later
      * spawned for the primary heap, it's not guaranteed that all chain CCs
      * will have completed and been merged in the meantime.)
      *
      * The correct thing to do here is therefore to just keep the remset
      * entry. It will be merged and handled properly later.
      */

    HM_remember(s, args->newRemSet, remElem, false);
    return;
  }

  assert(isChunkInList(chunk, HM_HH_getChunkList(args->tgtHeap)));
  assert(chunk->tmpHeap == args->fromSpaceMarker);
  assert(HM_getLevelHead(chunk) == args->tgtHeap);

  // pointer p = objptrToPointer(remElem->object, NULL);
  // GC_header header = getHeader(p);
  // enum PinType pt = pinType(header);
  // uint32_t unpinDepth = unpinDepthOf(remElem->object);

  // assert (pt != PIN_NONE);

  if (remElem->from != BOGUS_OBJPTR)
  {

    // uint32_t opDepth = HM_HH_getDepth(args->tgtHeap);
    // if (unpinDepth > opDepth && pt == PIN_ANY) {
      // tryPinDec(remElem->object, opDepth);
    // }

    HM_chunk fromChunk = HM_getChunkOf(objptrToPointer(remElem->from, NULL));
    assert(fromChunk->tmpHeap != args->toSpaceMarker);

    if (fromChunk->tmpHeap == args->fromSpaceMarker) {
      assert(isChunkInList(fromChunk, HM_HH_getChunkList(args->tgtHeap)));
      return;
    }

    /* otherwise, object stays pinned, and we have to keep this remembered
    * entry into the toSpace. */
  } else {
    GC_header header = getHeader(objptrToPointer(remElem->object, NULL));
    if (pinType(header) == PIN_ANY &&
      unpinDepthOfH(header) >= HM_HH_getDepth(args->tgtHeap)) {
      return;
    }
  }

  HM_remember(s, args->newRemSet, remElem, false);

  /** SAM_NOTE: The goal of the following was to filter remset entries
    * to only keep the "shallowest" entries. But this is really tricky,
    * because all three of the unpinDepth, opDepth, and fromDepth can
    * concurrently change (due to joins, concurrent pins, etc.)
    *
    * Perhaps the concurrency really isn't that bad, because we know that
    * all three values can only decrease due to concurrent operations. But
    * for now, I don't feel like working through all the cases.
    */
#if 0
  uint32_t unpinDepth = unpinDepthOf(op);
  uint32_t fromDepth = HM_HH_getDepth(HM_getLevelHead(fromChunk));
  if (fromDepth > unpinDepth) {
    /** Can forget any down-pointer that came from shallower than the
      * shallowest from-object.
      */
    return;
  }
  assert(opDepth < unpinDepth || fromDepth == unpinDepth);
#endif

  assert(isChunkInList(chunk, HM_HH_getChunkList(args->tgtHeap)));
  assert(HM_getLevelHead(chunk) == args->tgtHeap);
}


void CC_filterPinned(
  GC_state s,
  uint32_t initialDepth,
  HM_HierarchicalHeap hh,
  void* fromSpaceMarker,
  void* toSpaceMarker)
{
  HM_remSet oldRemSet = HM_HH_getRemSet(hh);
  struct HM_remSet newRemSet;
  HM_initRemSet(&newRemSet);

  LOG(LM_CC_COLLECTION, LL_INFO,
    "num pinned initially: %zu",
    HM_numRemembered(HM_HH_getRemSet(hh)));

  struct CC_tryUnpinOrKeepPinnedArgs args =
    { .newRemSet = &newRemSet
    , .tgtHeap = hh
    , .fromSpaceMarker = fromSpaceMarker
    , .toSpaceMarker = toSpaceMarker
    };

  struct HM_foreachDownptrClosure closure =
    { .fun = CC_tryUnpinOrKeepPinned
    , .env = (void*)&args
    };

  /** Save "valid" entries to newRemSet, throw away old entries, and store
    * valid entries back into the main remembered set.
    */
  HM_foreachRemembered(s, oldRemSet, &closure, false);

  struct CC_chunkInfo info =
    {.initialDepth = initialDepth,
     .finalDepth = HM_HH_getDepth(hh),
     .procNum = s->procNumber,
     .freedType = CC_FREED_REMSET_CHUNK};
  struct writeFreedBlockInfoFnClosure infoc =
    {.fun = CC_writeFreeChunkInfo, .env = &info};

  // HM_freeRemSetWithInfo(s, oldRemSet, &infoc);
  // this reintializes the private remset
  HM_freeChunksInListWithInfo(s, &(oldRemSet->private), &infoc, BLOCK_FOR_REMEMBERED_SET);
  assert (newRemSet.public.firstChunk == NULL);
  // this moves all data into remset of hh
  HM_appendRemSet(oldRemSet, &newRemSet);

  // assert(HM_HH_getRemSet(hh)->firstChunk == newRemSet.firstChunk);
  // assert(HM_HH_getRemSet(hh)->lastChunk == newRemSet.lastChunk);
  // assert(HM_HH_getRemSet(hh)->size == newRemSet.size);
  // assert(HM_HH_getRemSet(hh)->usedSize == newRemSet.usedSize);

  LOG(LM_CC_COLLECTION, LL_INFO,
    "num pinned after filter: %zu",
    HM_numRemembered(HM_HH_getRemSet(hh)));
}

/* ========================================================================= */

#if 0
void CC_filterDownPointers(GC_state s, HM_chunkList x, HM_HierarchicalHeap hh){
  /** There is no race here, because for truly concurrent GC (depth 1), the
    * hh has been split.
    */

  DIE(
    "TODO: CC_filterDownPointers: need to handle pinning. "
    "Fix this function as well as HM_foreachRemembered calls in "
    "CC_collectWithRoots"
  );

  HM_chunkList y = HM_HH_getRemSet(hh);
  struct HM_foreachDownptrClosure bucketIfValidAtListClosure =
  {.fun = bucketIfValidAtList, .env = (void*)x};

  /** Save "valid" entries to x, throw away old entries in y, before storing
    * valid entries back in y.
    */
  HM_foreachRemembered(s, y, &bucketIfValidAtListClosure);
  HM_freeChunksInList(s, y);
  *y = *x;
}
#endif


void CC_collectWithRoots(
  GC_state s,
  HM_HierarchicalHeap targetHH,
  __attribute__((unused)) GC_thread thread,
  size_t *outputBytesSaved,
  size_t *outputNumObjectsMarked)
{
  getStackCurrent(s)->used = sizeofGCStateCurrentStackUsed(s);
  getThreadCurrent(s)->exnStack = s->exnStack;
  HM_HH_updateValues(s, getThreadCurrent(s), s->frontier);

  struct timespec startTime;
  struct timespec stopTime;

  Trace0(EVENT_CGC_ENTER);
  timespec_now(&startTime);

  LOG(LM_CC_COLLECTION, LL_INFO,
    "CC collecting heap %p at depth %u",
    (void*)targetHH,
    HM_HH_getDepth(targetHH));

  ConcurrentPackage cp = HM_HH_getConcurrentPack(targetHH);
  HM_assertChunkListInvariants(HM_HH_getChunkList(targetHH));
  ensureCallSanity(s, targetHH, cp);
  // At the end of collection, repList will contain all the chunks that have
  // some object that is reachable from the roots. origList will contain the
  // chunks in which all objects are garbage. Before exiting, chunks in
  // origList are added to the free list.

  uint32_t initialDepth = HM_HH_getDepth(targetHH);

  struct HM_chunkList _repList;
  HM_chunkList repList = &(_repList);
  HM_initChunkList(repList);
  HM_chunkList origList = HM_HH_getChunkList(targetHH);

  HM_assertChunkListInvariants(origList);

  ConcurrentCollectArgs lists = {
    .origList = origList,
    .repList  = repList,
    .toHead = (void*)repList,
    .fromHead = (void*) &(origList),
    .bytesSaved = 0,
    .numObjectsMarked = 0
  };
  CC_workList_init(s, &(lists.worklist));
  HM_initChunkList(&(lists.markedObjects));

  HH_EBR_enterQuiescentState(s);

  // JATIN_NOTE: Some HM_hierarchical objects in origList
  // might not be reachable from the mutator roots.
  // So, I assign the levelHead of all chunks in the list to targetHH.
  // Then I explicitly preserve the chunk that contains targetHH.
  for(HM_chunk T = HM_getChunkListFirstChunk(origList); T!=NULL; T = T->nextChunk) {
#if ASSERT2
    // there were some issues with stack chunks
    // preserving for future debugging
      HM_chunk stackChunk =  HM_getChunkOf(thread->stack);
      if (T!=stackChunk && HM_getLevelHead(T) != targetHH) {
        printf("%s\n", "this is failing");
        assert(0);
      }
#endif
    assert(T->tmpHeap == NULL);
    T->tmpHeap = lists.fromHead;
    T->levelHead = HM_HH_getUFNode(targetHH);
    assert(T->levelHead->representative == NULL);
    assert(T->levelHead->payload == targetHH);
  }

  // forward down pointers
  // struct HM_chunkList downPtrs;
  // HM_initChunkList(&downPtrs);
  // CC_filterDownPointers(s, &downPtrs, targetHH);

  // struct HM_chunkList pinnedChunks;
  // HM_initChunkList(&pinnedChunks);
  CC_filterPinned(s, initialDepth, targetHH, lists.fromHead, lists.toHead);

  struct HM_foreachDownptrClosure forwardPinnedClosure =
    {.fun = forwardPinned, .env = (void*)&lists};
  HM_foreachRemembered(s, HM_HH_getRemSet(targetHH), &forwardPinnedClosure, false);

  // forward closures, stack and deque?
  forceForward(s, &(cp->snapLeft), &lists);
  forceForward(s, &(cp->snapRight), &lists);
  forceForward(s, &(cp->snapTemp), &lists);
  // forceForward(s, &(s->wsQueue), &lists);
  forceForward(s, &(cp->stack), &lists);
  forceForward(s, &(cp->additionalStack), &lists);

  markLoop(s, &lists);

  // JATIN_NOTE: This is important because the stack object of the thread we are collecting
  // often changes the level it is at. So it might in fact be at depth = 1.
  // It is important that we only mark the stack and not scan it.
  // Scanning the stack races with the thread using it.


  struct HM_chunkList removedFromCCBag_;
  HM_chunkList removedFromCCBag = &removedFromCCBag_;
  HM_initChunkList(removedFromCCBag);

  struct HM_chunkList tempRemovedFromCCBag_;
  HM_chunkList tempRemovedFromCCBag = &tempRemovedFromCCBag_;
  HM_initChunkList(tempRemovedFromCCBag);

  while (!CC_closeStack(cp, tempRemovedFromCCBag)) {
    forEachObjptrInCCStackBag(
      s,
      tempRemovedFromCCBag,
      tryMarkAndMarkLoop,
      &lists);
    HM_appendChunkList(removedFromCCBag, tempRemovedFromCCBag);
    HM_initChunkList(tempRemovedFromCCBag);

    markLoop(s, &lists);
  }

  assert(CC_workList_isEmpty(s, &(lists.worklist)));
  assert(NULL == tempRemovedFromCCBag->firstChunk);

  // saveNoForward(s, (void*)(thread->stack), &lists);
  // saveNoForward(s, (void*)thread, &lists);

  // forEachObjptrinStack(s, cp->rootList, forwardPtrChunk, &lists);

// #if ASSERT
//   if (HM_HH_getDepth(targetHH) != 1){
//     struct GC_foreachObjptrClosure printObjPtrInScopeClosure =
//     {.fun = printObjPtrInScopeFunction, .env =  &lists};
//     foreachObjptrInObject(
//       s,
//       objptrToPointer(thread->stack, NULL),
//       &trueObjptrPredicateClosure,
//       &printObjPtrInScopeClosure,
//       FALSE);
//   }
// #endif

  /* Unmark exactly the objects this collection marked: rememberMarked
   * recorded each of them once, when it was marked. Nothing else sets or
   * clears the mark of an object in this collection's scope until here:
   * local collections skip levels with a collection in progress
   * (minDepthWithoutCC), and other concurrent collections only mark objects
   * in chunks they have claimed. Tracing from the roots again would not find
   * them all, because the mutator can make a marked object reachable only
   * through objects outside the scope, and the write barrier does not record
   * old values that are already marked. An object left marked would be
   * treated as already traced by the next collection of this heap, which
   * could then free the chunks of its live children. */
  for (HM_chunk chunk = HM_getChunkListFirstChunk(&(lists.markedObjects));
       chunk != NULL;
       chunk = chunk->nextChunk)
  {
    for (pointer q = HM_getChunkStart(chunk);
         q < HM_getChunkFrontier(chunk);
         q += sizeof(objptr))
    {
      pointer p = objptrToPointer(*(objptr*)q, NULL);
      assert(CC_isPointerMarked(p));
      if (CC_isPointerMarked(p))
        markObj(p);
    }
  }
  HM_freeChunksInListWithInfo(s, &(lists.markedObjects), NULL, BLOCK_FOR_GC_WORKLIST);

  HM_freeChunksInListWithInfo(s, removedFromCCBag, NULL, BLOCK_FOR_FORGOTTEN_SET);

  assert(CC_workList_isEmpty(s, &(lists.worklist)));
  CC_workList_free(s, &(lists.worklist));

#if ASSERT2 // just contains code that is sometimes useful for debugging.
  HM_assertChunkListInvariants(origList);
  HM_assertChunkListInvariants(repList);

  int lenFree = 0;
  int lenRep = 0;
  HM_chunk Q = origList->firstChunk;
  // assert(Q==NULL);
  while(Q!=NULL) {
    lenFree++;
    Q = Q->nextChunk;
  }

  Q = repList->firstChunk;
  while(Q!=NULL){
    lenRep++;
    assert(Q->tmpHeap == lists.toHead);
    assert(HM_getLevelHead(Q) == targetHH);
    Q = Q->nextChunk;
  }
  assert(lenRep+lenFree == lenOrig);
  printf("%s %d \n", "Chunks Collected = ", lenFree);

  printf("%s", "collected chunks: ");
  for(HM_chunk chunk = origList->firstChunk; chunk!=NULL; chunk = chunk->nextChunk){
    printf("%p", chunk);
    assert(chunk->tmpHeap == lists.fromHead);
    assert(HM_getLevelHead(chunk) == targetHH);
  }
  printf("\n");
  // safety code
  int countStopGapChunks = 0;
  int stopGapMem = 0;
  HM_chunk chunk = origList->firstChunk;
  while (chunk!=NULL)  {
    HM_chunk tChunk = chunk->nextChunk;
    assert(chunk->tmpHeap == lists.fromHead);
    if(chunk->startGap != 0) {
      saveChunk(chunk, &lists);
      countStopGapChunks++;
      stopGapMem+=(HM_getChunkSize(chunk));
    }
    chunk=tChunk;
  }
#endif

  /* Keep the chunks that suspect entries still point into, even though
   * nothing in them is live: this collection can't find those entries to
   * drop them, and the clear at a join writes the object's header (#261).
   * No race with the counts: nothing in these chunks is reachable, so no
   * entry can be added for them, and a count that goes to zero after it is
   * read only means the chunk is kept until the next collection. */
  for (HM_chunk chunk = HM_getChunkListFirstChunk(origList); chunk != NULL; )
  {
    HM_chunk next = chunk->nextChunk;
    if (0 != __atomic_load_n(&(chunk->numSuspects), __ATOMIC_SEQ_CST))
      saveChunk(chunk, &lists);
    chunk = next;
  }

  uint64_t bytesSaved =  HM_getChunkListUsedSize(repList);
  uint64_t bytesScanned =  HM_getChunkListUsedSize(repList)
                          + HM_getChunkListUsedSize(origList);

  /* Release on the second store: checkPolicyforRoot reads the survivors
   * once it sees the zero. */
  __atomic_store_n(&(cp->bytesSurvivedLastCollection), bytesSaved,
                   __ATOMIC_RELAXED);
  __atomic_store_n(&(cp->bytesAllocatedSinceLastCollection), 0,
                   __ATOMIC_RELEASE);

  struct HM_chunkList _deleteList;
  HM_chunkList deleteList = &(_deleteList);
  HM_initChunkList(deleteList);

  HM_chunk chunk = HM_getChunkListFirstChunk(origList);
  while (chunk!=NULL) {
    HM_chunk tChunk = chunk->nextChunk;
    chunk->levelHead = NULL;
    chunk->tmpHeap  = NULL;
    if(HM_getChunkSize(chunk) > 2 * (HM_BLOCK_SIZE)) {
      HM_unlinkChunk(origList, chunk);
      HM_appendChunk(deleteList, chunk);
    }
    chunk = tChunk;
  }

  uint32_t finalDepth = HM_HH_getDepth(targetHH);

  struct CC_chunkInfo info =
    {.initialDepth = initialDepth,
     .finalDepth = finalDepth,
     .procNum = s->procNumber,
     .freedType = CC_FREED_NORMAL_CHUNK};
  struct writeFreedBlockInfoFnClosure infoc =
    {.fun = CC_writeFreeChunkInfo, .env = &info};

  /** SAM_NOTE: TODO: deleteList no longer needed, because
    * block allocator handles that.
    */
  HM_freeChunksInListWithInfo(s, origList, &infoc, BLOCK_FOR_HEAP_CHUNK);
  HM_freeChunksInListWithInfo(s, deleteList, &infoc, BLOCK_FOR_HEAP_CHUNK);

  for(HM_chunk chunk = repList->firstChunk;
    chunk!=NULL; chunk = chunk->nextChunk) {
    chunk->tmpHeap = NULL;
  }

  // HM_appendChunkList(repList, origList);
  *(origList) = *(repList);

  HM_chunk stackChunk = HM_getChunkOf(objptrToPointer(cp->stack, NULL));
  assert(!(stackChunk->mightContainMultipleObjects));
  assert(HM_HH_getChunkList(HM_getLevelHead(stackChunk)) == origList);
  assert(isChunkInList(stackChunk, origList));
  assert(bytesSaved >= HM_getChunkUsedSize(stackChunk));
  bytesSaved -= HM_getChunkUsedSize(stackChunk);
  HM_unlinkChunk(origList, stackChunk);
  info.freedType = CC_FREED_STACK_CHUNK;
  HM_freeChunkWithInfo(s, stackChunk, &infoc, BLOCK_FOR_HEAP_CHUNK);
  info.freedType = CC_FREED_NORMAL_CHUNK;
  cp->stack = BOGUS_OBJPTR;

  if (cp->additionalStack != BOGUS_OBJPTR) {
    HM_chunk aStackChunk =
      HM_getChunkOf(objptrToPointer(cp->additionalStack, NULL));
    assert(!(aStackChunk->mightContainMultipleObjects));
    assert(HM_HH_getChunkList(HM_getLevelHead(aStackChunk)) == origList);
    assert(isChunkInList(aStackChunk, origList));
    HM_unlinkChunk(origList, aStackChunk);
    info.freedType = CC_FREED_STACK_CHUNK;
    HM_freeChunkWithInfo(s, aStackChunk, &infoc, BLOCK_FOR_HEAP_CHUNK);
    info.freedType = CC_FREED_NORMAL_CHUNK;
    cp->additionalStack = BOGUS_OBJPTR;
  }

// #if ASSERT
//   struct HM_foreachDownptrClosure checkRemEntryClosure =
//     {.fun = checkRemEntry, .env = &lists};
//   HM_foreachRemembered(s, HM_HH_getRemSet(targetHH), &checkRemEntryClosure);
// #endif

  HH_EBR_leaveQuiescentState(s);

  /** This is safe (no race with any zips), because `targetHH` is split off
    * from the main spine of the program.
    */
  HM_HH_freeAllDependants(s, targetHH, TRUE);

  HM_assertChunkListInvariants(origList);

  timespec_now(&stopTime);
  timespec_sub(&stopTime, &startTime);
  timespec_add(&(s->cumulativeStatistics->timeCC), &stopTime);
  s->cumulativeStatistics->numCCs++;
  assert(bytesScanned >= bytesSaved);
  uintmax_t bytesReclaimed = bytesScanned-bytesSaved;
  s->cumulativeStatistics->bytesInScopeForCC += bytesScanned;
  s->cumulativeStatistics->bytesReclaimedByCC += bytesReclaimed;

  if (outputBytesSaved != NULL) {
    *outputBytesSaved = lists.bytesSaved;
  }

  if (outputNumObjectsMarked != NULL) {
    *outputNumObjectsMarked = lists.numObjectsMarked;
  }

  Trace0(EVENT_CGC_LEAVE);
  
  return;
}

#endif
