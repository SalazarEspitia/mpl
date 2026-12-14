/* Copyright (C) 2018 Sam Westrick
 * Copyright (C) 2015 Ram Raghunathan.
 *
 * MLton is released under a HPND-style license.
 * See the file MLton-LICENSE for details.
 */

#include "chunk.h"

/******************************/
/* Static Function Prototypes */
/******************************/

/**
 * A function to pass to ChunkPool_iteratedFree() for batch freeing of chunks
 * from a level list
 *
 * @param arg a struct FreeLevelListIteratorArgs* cast to void*
 *
 * @return pointer to chunk if it exists, NULL otherwise.
 */
// void* HM_freeLevelListIterator(void* arg);

/************************/
/* Function Definitions */
/************************/
#if (defined (MLTON_GC_INTERNAL_FUNCS))

size_t HM_BLOCK_SIZE;
size_t HM_ALLOC_SIZE;

/*
HM_chunk mmapNewChunk(size_t chunkWidth);
HM_chunk mmapNewChunk(size_t chunkWidth) {
  assert(isAligned(chunkWidth, HM_BLOCK_SIZE));
  size_t bs = HM_BLOCK_SIZE;
  pointer start = (pointer)GC_mmapAnon(NULL, chunkWidth + bs);
  if (MAP_FAILED == start) {
    return NULL;
  }
  start = (pointer)(uintptr_t)align((uintptr_t)start, bs);
  HM_chunk result = HM_initializeChunk(start, start + chunkWidth);

  LOG(LM_CHUNK, LL_INFO,
    "Mapped a new region of size %zu",
    chunkWidth + bs);

  return result;
}
*/

void HM_configChunks(GC_state s) {
  assert(isAligned(s->controls->blockSize, GC_MODEL_MINALIGN));
  assert(s->controls->blockSize >= GC_HEAP_LIMIT_SLOP);
  assert(isAligned(s->controls->allocChunkSize, s->controls->blockSize));
  HM_BLOCK_SIZE = s->controls->blockSize;
  HM_ALLOC_SIZE = s->controls->allocChunkSize;
}

void HM_prependChunk(HM_chunkList list, HM_chunk chunk) {
  chunk->nextChunk = list->firstChunk;
  if (list->firstChunk != NULL) {
    list->firstChunk->prevChunk = chunk;
  }
  if (list->lastChunk == NULL) {
    list->lastChunk = chunk;
  }
  list->firstChunk = chunk;
  list->size += HM_getChunkSize(chunk);
  list->usedSize += HM_getChunkUsedSize(chunk);
}

void HM_appendChunk(HM_chunkList list, HM_chunk chunk) {
  chunk->prevChunk = list->lastChunk;
  if (list->lastChunk != NULL) {
    list->lastChunk->nextChunk = chunk;
  }
  if (list->firstChunk == NULL) {
    list->firstChunk = chunk;
  }
  list->lastChunk = chunk;
  list->size += HM_getChunkSize(chunk);
  list->usedSize += HM_getChunkUsedSize(chunk);
}


/* Set up and return a pointer to a new chunk between start and end. Note that
 * the returned pointer is equal to start, and thus each of
 * {start, end, end - start} must be aligned on the block size. */
HM_chunk HM_initializeChunk(pointer start, pointer end) {
  assert(start != NULL);
  assert(end != NULL);
  assert(isAligned((size_t)start, HM_BLOCK_SIZE));
  assert(isAligned((size_t)end, HM_BLOCK_SIZE));
  assert(start + HM_BLOCK_SIZE <= end);
  HM_chunk chunk = (HM_chunk)start;

  chunk->frontier = start + sizeof(struct HM_chunk);
  chunk->limit = end;
  chunk->nextChunk = NULL;
  chunk->prevChunk = NULL;
  // chunk->nextAdjacent = NULL;
  // chunk->prevAdjacent = NULL;
  chunk->levelHead = NULL;
  chunk->startGap = 0;
  chunk->pinnedDuringCollection = FALSE;
  chunk->mightContainMultipleObjects = TRUE;
  chunk->tmpHeap = NULL;
  chunk->decheckState = DECHECK_BOGUS_TID;
  chunk->retireChunk = FALSE;
  chunk->magic = CHUNK_MAGIC;
  chunk->numSuspects = 0;

#if ASSERT
  /* clear out memory to quickly catch some memory safety errors */
  // memset(chunk->frontier, 0xAE, (size_t)(chunk->limit - chunk->frontier));
#endif

  return chunk;
}


HM_chunk HM_getFreeChunkWithPurpose(GC_state s, size_t bytesRequested, enum BlockPurpose purpose) {
  size_t chunkWidth =
    align(bytesRequested + sizeof(struct HM_chunk), HM_BLOCK_SIZE);
  size_t numBlocks = chunkWidth / HM_BLOCK_SIZE;
  Blocks start = allocateBlocksWithPurpose(s, numBlocks, purpose);
  SuperBlock container = start->container;
  numBlocks = start->numBlocks;
  HM_chunk result =
    HM_initializeChunk((pointer)start, (pointer)start + chunkWidth);
  result->container = container;
  result->numBlocks = numBlocks;
  return result;
}


HM_chunk HM_getFreeChunk(GC_state s, size_t bytesRequested) {
  return HM_getFreeChunkWithPurpose(s, bytesRequested, BLOCK_FOR_UNKNOWN_PURPOSE);
}


struct writeChunkInfoArgs {
  writeFreedBlockInfoFn fun;
  void* env;
  pointer chunkFront;
  struct HM_chunk descriptor;
};

void writeChunkInfo(
  GC_state s,
  char* infoBuffer,
  size_t bufferLen,
  void* rawArgs)
{
  struct writeChunkInfoArgs *args = rawArgs;

  pointer chunkStart =
    args->chunkFront + sizeof(struct HM_chunk) + args->descriptor.startGap;

  int numCharsWritten =
    snprintf(infoBuffer, bufferLen,
      "[multiobject %s; gap %u; used %zu] ",
      (args->descriptor.mightContainMultipleObjects? "yes" : "no"),
      args->descriptor.startGap,
      (size_t)(args->descriptor.frontier - chunkStart));

  if (numCharsWritten < 0)
    DIE("writeChunkInfo failed");

  char* newBufferStart = infoBuffer + numCharsWritten;
  size_t newBufferLen = bufferLen - numCharsWritten;

  // Now call the block info fn
  if (NULL != args->fun)
    args->fun(s, newBufferStart, newBufferLen, args->env);
}


void HM_freeChunkWithInfo(
  GC_state s,
  HM_chunk chunk,
  writeFreedBlockInfoFnClosure f,
  enum BlockPurpose purpose)
{
  /* No suspect entry points into a chunk that is being freed: whichever
   * collection frees an object has seen its entry and dropped it, or (a
   * concurrent collection) keeps the chunk instead. See ES_countSuspect. */
  assert(0 == chunk->numSuspects);

  struct writeChunkInfoArgs args;
  if (NULL != f) {
    args.fun = f->fun;
    args.env = f->env;
  }
  else {
    args.fun = NULL;
    args.env = NULL;
  }
  args.chunkFront = (pointer)chunk;
  args.descriptor = *chunk;
  struct writeFreedBlockInfoFnClosure c =
    {.fun = writeChunkInfo, .env = &args};

  // ensure the sanity check is disrupted, for debugging
  chunk->magic = 0xfacefade;

  size_t numBlocks = chunk->numBlocks;
  SuperBlock container = chunk->container;
  Blocks bs = (Blocks)chunk;
  bs->numBlocks = numBlocks;
  bs->container = container;
  bs->purpose = purpose;
  freeBlocks(s, bs, &c);
}

void HM_freeChunk(GC_state s, HM_chunk chunk) {
  HM_freeChunkWithInfo(s, chunk, NULL, BLOCK_FOR_UNKNOWN_PURPOSE);
}

void HM_freeChunksInListWithInfo(
  GC_state s,
  HM_chunkList list,
  writeFreedBlockInfoFnClosure f,
  enum BlockPurpose purpose)
{
  HM_chunk chunk = list->firstChunk;
  while (chunk != NULL) {
    HM_chunk next = chunk->nextChunk;
    HM_freeChunkWithInfo(s, chunk, f, purpose);
    chunk = next;
  }
  HM_initChunkList(list);
}

void HM_freeChunksInList(GC_state s, HM_chunkList list) {
  HM_freeChunksInListWithInfo(s, list, NULL, BLOCK_FOR_UNKNOWN_PURPOSE);
}

HM_chunk HM_allocateChunkWithPurpose(
  GC_state s,
  HM_chunkList list,
  size_t bytesRequested,
  enum BlockPurpose purpose)
{
  HM_chunk chunk = HM_getFreeChunkWithPurpose(s, bytesRequested, purpose);

  if (NULL == chunk) {
    DIE("Out of memory. Unable to allocate chunk of size %zu.",
        bytesRequested);
    return NULL;
  }

  assert(chunk->frontier == HM_getChunkStart(chunk));
  assert(chunk->mightContainMultipleObjects);
  assert((size_t)(chunk->limit - chunk->frontier) >= bytesRequested);

  HM_appendChunk(list, chunk);

  return chunk;
}


HM_chunk HM_allocateChunk(GC_state s, HM_chunkList list, size_t bytesRequested) {
  return HM_allocateChunkWithPurpose(s, list, bytesRequested, BLOCK_FOR_UNKNOWN_PURPOSE);
}


void HM_initChunkList(HM_chunkList list) {
  list->firstChunk = NULL;
  list->lastChunk = NULL;
  list->size = 0;
  list->usedSize = 0;
}

void unlinkChunk_(HM_chunkList list, HM_chunk chunk, bool preserveLevelHead)
{

// #if ASSERT
//   HM_assertChunkListInvariants(list);
// #endif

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

  if (!preserveLevelHead) chunk->levelHead = NULL;
  chunk->prevChunk = NULL;
  chunk->nextChunk = NULL;

// #if ASSERT
//   HM_assertChunkListInvariants(list);
// #endif

}


void HM_unlinkChunk(HM_chunkList list, HM_chunk chunk) {
  unlinkChunk_(list, chunk, FALSE);
}

void HM_unlinkChunkPreserveLevelHead(HM_chunkList list, HM_chunk chunk) {
  unlinkChunk_(list, chunk, TRUE);
}


void HM_forwardHHObjptrsInChunkList(
  GC_state s,
  HM_chunk chunk,
  pointer start,

  GC_objptrPredicateFun predicate,
  void *predicateArgs,
  GC_foreachObjptrFun forwardHHObjptrFunc,
  struct ForwardHHObjptrArgs* forwardHHObjptrArgs)
{
  assert(NULL != chunk);
  assert(HM_getChunkStart(chunk) <= start);
  assert(start <= HM_getChunkFrontier(chunk));

  pointer p = start;

  struct GC_foreachObjptrClosure forwardHHObjptrClosure =
    {.fun = forwardHHObjptrFunc, .env = forwardHHObjptrArgs};
  struct GC_objptrPredicateClosure predicateClosure =
    {.fun = predicate, .env = predicateArgs};

  while (NULL != chunk) {

    /* Can I use foreachObjptrInRange() for this? */
    while (p != chunk->frontier) {
      assert(p < chunk->frontier);
      p = advanceToObjectData(s, p);

      forwardHHObjptrArgs->containingObject = pointerToObjptr(p, NULL);
      p = foreachObjptrInObject(s,
                                p,
                                &predicateClosure,
                                &forwardHHObjptrClosure,
                                FALSE);
    }

    chunk = chunk->nextChunk;
    if (chunk != NULL) {
      p = HM_getChunkStart(chunk);
    }
  }

  forwardHHObjptrArgs->containingObject = BOGUS_OBJPTR;
}

pointer HM_getChunkFrontier(HM_chunk chunk) {
  return chunk->frontier;
}

pointer HM_getChunkLimit(HM_chunk chunk) {
  return chunk->limit;
}

void HM_foreachObjInChunk(GC_state s, HM_chunk chunk, HM_foreachObjClosure f) {
    pointer p = HM_getChunkStart(chunk);
    pointer frontier = HM_getChunkFrontier(chunk);
    while (p < frontier) {
      p = advanceToObjectData(s, p);
      f->fun(s, p, f->env);
      p += sizeofObjectNoMetaData(s, p);
    }
}

void HM_foreachObjInChunkList(GC_state s, HM_chunkList list,
                                        HM_foreachObjClosure f) {
  HM_chunk chunk = HM_getChunkListFirstChunk(list);
  while(chunk!=NULL) {
    HM_foreachObjInChunk(s, chunk, f);
    chunk = chunk->nextChunk;
  }
}

void checkObj(GC_state s, pointer p, void*args) {
  assert(!hasFwdPtr(p));
  (void)s;
  (void)p;
  (void)args;
}

void traverseEachObjInChunkList(GC_state s, HM_chunkList list) {
  #if ASSERT
  struct HM_foreachObjClosure checkObjClosure = {
    .fun  = checkObj,
    .env = NULL
  };
  HM_foreachObjInChunkList(s, list, &checkObjClosure);
  #endif

  (void)s;
  (void)list;
}

size_t HM_getChunkUsedSize(HM_chunk chunk) {
  return (size_t)chunk->frontier - (size_t)HM_getChunkStart(chunk);
}

size_t HM_getChunkSize(HM_chunk chunk) {
  return chunk->limit - (pointer)chunk;
}

size_t HM_getChunkSizePastFrontier(HM_chunk chunk) {
  assert(chunk->frontier <= chunk->limit);
  return (size_t)chunk->limit - (size_t)chunk->frontier;
}

pointer HM_getChunkStart(HM_chunk chunk) {
  return (pointer)chunk + sizeof(struct HM_chunk) + chunk->startGap;
}

pointer HM_shiftChunkStart(HM_chunk chunk, size_t bytes) {
  pointer oldStart = HM_getChunkStart(chunk);

  /* if we've already committed to a particular chunk start (by allocating a
   * GC-traceable object and moving the frontier) then the gap cannot be
   * shifted. */
  if (HM_getChunkFrontier(chunk) != oldStart)
    return NULL;

  /* the gap must end on an 8-byte boundary */
  size_t bytesAligned8 = align(bytes, 8);

  /* startGaps have to be small! */
  if (bytesAligned8 > UINT8_MAX ||
      bytesAligned8 + chunk->startGap > UINT8_MAX)
    return NULL;

  chunk->startGap = chunk->startGap + (uint8_t)bytesAligned8;
  chunk->frontier = HM_getChunkStart(chunk);

  return oldStart;
}

pointer HM_getChunkStartGap(HM_chunk chunk) {
  if (0 == chunk->startGap) {
    return NULL;
  }
  return (pointer)chunk + sizeof(struct HM_chunk);
}

HM_chunk HM_getChunkListLastChunk(HM_chunkList list) {
  if (NULL == list) {
    return NULL;
  }

  return list->lastChunk;
}

HM_chunk HM_getChunkListFirstChunk(HM_chunkList list) {
  if (NULL == list) {
    return NULL;
  }

  return list->firstChunk;
}

size_t HM_getChunkListSize(HM_chunkList list) {
  assert(list != NULL);
  return list->size;
}

size_t HM_getChunkListUsedSize(HM_chunkList list) {
  assert(list != NULL);
  return list->usedSize;
}

pointer HM_storeInChunkListWithPurpose(GC_state s, HM_chunkList chunkList, void* p, size_t objSize, enum BlockPurpose purpose) {
  HM_chunk chunk = HM_getChunkListLastChunk(chunkList);
  if (NULL == chunk || HM_getChunkSizePastFrontier(chunk) < objSize) {
    chunk = HM_allocateChunkWithPurpose(s, chunkList, objSize, purpose);
  }

  assert(NULL != chunk);
  assert(HM_getChunkSizePastFrontier(chunk) >= objSize);
  pointer frontier = HM_getChunkFrontier(chunk);
  HM_updateChunkFrontierInList(
      chunkList,
      chunk,
      frontier + objSize);

  memcpy(frontier, p, objSize);
  return frontier;
}

pointer HM_storeInChunkList(GC_state s, HM_chunkList chunkList, void* p, size_t objSize) {
  return HM_storeInChunkListWithPurpose(s, chunkList, p, objSize, BLOCK_FOR_UNKNOWN_PURPOSE);
}

HM_HierarchicalHeap HM_getLevelHead(HM_chunk chunk) {
  assert(chunk != NULL);
  assert(chunk->magic == CHUNK_MAGIC);
  /* Relaxed: path compression, the CC and the LGC store it concurrently. */
  HM_UnionFindNode cursor =
    __atomic_load_n(&(chunk->levelHead), __ATOMIC_RELAXED);
  assert(cursor != NULL);
  while (cursor->representative != NULL) {
    cursor = cursor->representative;
  }
  assert(NULL != cursor->payload);
  return cursor->payload;
}

/* probe-lh-race: TEST ONLY, not for merging. With MPL_LH_RACE set:
 * A, the first path compression that would store into a chunk of a heap
 * deeper than its own thread (reached by entanglement), parks before its
 * store; B, the owner, waits at its next join of a heap with dependants until
 * A is parked; B's next local collection that keeps the chunk releases A
 * after retiring the dependants, waits for A's store and reports the
 * chunk's levelHead before and after it. See tests/lh-race. */
enum { LH_IDLE, LH_CLAIMED, LH_PARKED, LH_RELEASED, LH_STORED, LH_OFF = 9 };
static int probeLhOn = -1;
static int probeLhState = LH_IDLE;
static HM_chunk probeLhChunk;
static HM_UnionFindNode probeLhStart, probeLhCursor, probeLhWatch;
static int32_t probeLhProc = -1;

static bool probeLhEnabled(void) {
  int on = __atomic_load_n(&probeLhOn, __ATOMIC_RELAXED);
  if (on < 0) {
    on = (NULL != getenv("MPL_LH_RACE"));
    __atomic_store_n(&probeLhOn, on, __ATOMIC_RELAXED);
  }
  return on;
}

static int probeLhGet(void) {
  return __atomic_load_n(&probeLhState, __ATOMIC_SEQ_CST);
}

static bool probeLhCas(int from, int to) {
  return __atomic_compare_exchange_n(&probeLhState, &from, to, false,
                                     __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

/* Wait until the state reaches v (not LH_OFF); false after 20 s. */
static bool probeLhAwait(int v) {
  time_t t0 = time(NULL);
  int st;
  while ((st = probeLhGet()) < v) {
    if (time(NULL) - t0 > 20)
      return false;
    sched_yield();
  }
  return st != LH_OFF;
}

/* A, before the store. True if parked and released. */
static bool probeLhBeforeStore(HM_chunk chunk, HM_UnionFindNode start,
                               HM_UnionFindNode cursor) {
  if (cursor == start || !probeLhEnabled() || probeLhGet() != LH_IDLE)
    return false;
  GC_state s = pthread_getspecific(gcstate_key);
  if (NULL == s)
    return false;
  uint32_t d = HM_HH_getDepth(cursor->payload);
  if (d <= getThreadCurrent(s)->currentDepth)
    return false;
  if (!probeLhCas(LH_IDLE, LH_CLAIMED))
    return false;
  probeLhChunk = chunk;
  probeLhStart = start;
  probeLhCursor = cursor;
  probeLhProc = s->procNumber;
  fprintf(stderr,
          "lh-race: A (proc %d, depth %u) parked before its store: chunk %p, "
          "start %p, cursor %p (root of depth %u)\n",
          s->procNumber, getThreadCurrent(s)->currentDepth, (void*)chunk,
          (void*)start, (void*)cursor, d);
  __atomic_store_n(&probeLhState, LH_PARKED, __ATOMIC_SEQ_CST);
  if (probeLhAwait(LH_RELEASED))
    return true;
  if (probeLhCas(LH_PARKED, LH_OFF)) {
    fprintf(stderr, "lh-race: A timed out: no collection of the owner kept "
                    "the chunk (window not reached)\n");
    return false;
  }
  return LH_RELEASED == probeLhGet();
}

/* A, after the store (or the failed CAS). */
static void probeLhAfterStore(HM_chunk chunk) {
  fprintf(stderr, "lh-race: A done: chunk %p levelHead now %p\n",
          (void*)chunk,
          (void*)__atomic_load_n(&(chunk->levelHead), __ATOMIC_SEQ_CST));
  __atomic_store_n(&probeLhState, LH_STORED, __ATOMIC_SEQ_CST);
}

/* B, at a join that links leaf hh into its parent. */
static void probeLhBeforeLink(HM_HierarchicalHeap hh) {
  if (!probeLhEnabled() || probeLhGet() != LH_IDLE || 0 == hh->numDependants)
    return;
  fprintf(stderr, "lh-race: B waits to join depth %u (%zu dependants) "
                  "until A is parked\n",
          HM_HH_getDepth(hh), hh->numDependants);
  if (probeLhAwait(LH_PARKED))
    return;
  if (probeLhCas(LH_IDLE, LH_OFF))
    fprintf(stderr, "lh-race: B timed out: A never parked (window not "
                    "reached)\n");
}

/* Is node in one of this processor's HH EBR limbo bags? */
static bool probeLhRetiredHere(GC_state s, HM_UnionFindNode node) {
  struct EBR_local *l = &(s->hhEBR->local[s->procNumber]);
  for (int i = 0; i < 3; i++) {
    for (HM_chunk c = HM_getChunkListFirstChunk(&(l->limboBags[i]));
         NULL != c;
         c = c->nextChunk) {
      for (pointer p = HM_getChunkStart(c); p < HM_getChunkFrontier(c);
           p += sizeof(void*)) {
        if (*(void**)p == (void*)node)
          return true;
      }
    }
  }
  return false;
}

/* B, in a local collection, after the dependants are retired. */
static void probeLhAfterRetire(GC_state s) {
  if (!probeLhEnabled() || probeLhGet() != LH_PARKED)
    return;
  HM_chunk c = probeLhChunk;
  if (s->procNumber == probeLhProc || !c->pinnedDuringCollection)
    return;
  HM_UnionFindNode before = __atomic_load_n(&(c->levelHead), __ATOMIC_SEQ_CST);
  fprintf(stderr,
          "lh-race: B (proc %d) kept chunk %p with levelHead %p; A's cursor "
          "%p retired by this collection: %s; releasing A\n",
          s->procNumber, (void*)c, (void*)before, (void*)probeLhCursor,
          probeLhRetiredHere(s, probeLhCursor) ? "yes" : "no");
  __atomic_store_n(&probeLhWatch, probeLhCursor, __ATOMIC_SEQ_CST);
  if (!probeLhCas(LH_PARKED, LH_RELEASED))
    return;
  if (!probeLhAwait(LH_STORED)) {
    fprintf(stderr, "lh-race: B timed out waiting for A's store\n");
    return;
  }
  HM_UnionFindNode after = __atomic_load_n(&(c->levelHead), __ATOMIC_SEQ_CST);
  if (after == before)
    fprintf(stderr, "lh-race: RESULT OK: levelHead still %p\n", (void*)after);
  else
    fprintf(stderr, "lh-race: RESULT STALE: levelHead %p (retired), was %p\n",
            (void*)after, (void*)before);
}

/* EBR is freeing node: does the chunk still name it? */
static void probeLhOnFree(HM_UnionFindNode node) {
  if (!probeLhEnabled()
      || node != __atomic_load_n(&probeLhWatch, __ATOMIC_SEQ_CST))
    return;
  HM_UnionFindNode lh =
    __atomic_load_n(&(probeLhChunk->levelHead), __ATOMIC_SEQ_CST);
  fprintf(stderr, "lh-race: FREED node %p; chunk %p levelHead %p: %s\n",
          (void*)node, (void*)probeLhChunk, (void*)lh,
          lh == node ? "DANGLING" : "ok");
  __atomic_store_n(&probeLhWatch, NULL, __ATOMIC_SEQ_CST);
}

/* Path splitting (Jayanti and Tarjan): point each node at its grandparent
 * with a CAS. A two-pass "find root, then repoint" can create a cycle when
 * another processor links the root meanwhile (linkInto). See #227. */
HM_HierarchicalHeap HM_getLevelHeadPathCompress(HM_chunk chunk) {
  assert(chunk != NULL);
  assert(chunk->magic == CHUNK_MAGIC);

  HM_UnionFindNode start =
    __atomic_load_n(&(chunk->levelHead), __ATOMIC_RELAXED);
  assert(start != NULL);
  HM_UnionFindNode cursor = start;
  while (true) {
    HM_UnionFindNode parent =
      atomic_load_explicit(&(cursor->representative), memory_order_acquire);
    if (NULL == parent)
      break;

    HM_UnionFindNode grandparent =
      atomic_load_explicit(&(parent->representative), memory_order_acquire);
    if (NULL == grandparent) {
      cursor = parent;
      break;
    }

    HM_UnionFindNode expected = parent;
    atomic_compare_exchange_strong_explicit(
      &(cursor->representative), &expected, grandparent,
      memory_order_release, memory_order_relaxed);
    cursor = parent;
  }
  bool probeLh = probeLhBeforeStore(chunk, start, cursor); /* probe-lh-race */

  /* Relaxed: a stale store leaves a node on the path to the same root. */
  if (cursor != start) {
    __atomic_store_n(&(chunk->levelHead), cursor, __ATOMIC_RELAXED);
  }

  if (probeLh) probeLhAfterStore(chunk); /* probe-lh-race */
  assert(NULL != cursor->payload);
  return cursor->payload;
}


void HM_appendChunkList(HM_chunkList list1, HM_chunkList list2) {
  LOG(LM_CHUNK, LL_DEBUGMORE,
      "Appending %p into %p",
      ((void*)(list2)),
      ((void*)(list1)));

  assert(NULL != list1);

  if (NULL == list2) {
    /* nothing to append */
    return;
  }

  if (list1->lastChunk == NULL) {
    assert(list1->firstChunk == NULL);
    list1->firstChunk = list2->firstChunk;
  } else {
    assert(list1->lastChunk->nextChunk == NULL);
    list1->lastChunk->nextChunk = list2->firstChunk;
  }

  if (list2->firstChunk != NULL) {
    list2->firstChunk->prevChunk = list1->lastChunk;
    list1->lastChunk = list2->lastChunk;
  }

  list1->size += list2->size;
  list1->usedSize += list2->usedSize;

#if ASSERT
  list2->lastChunk = NULL;
#endif

  HM_assertChunkListInvariants(list1);
}

void HM_updateChunkFrontierInList(
  HM_chunkList list,
  HM_chunk chunk,
  pointer newFrontier)
{
  assert(HM_getChunkStart(chunk) <= newFrontier);
  assert(newFrontier <= chunk->limit);

  pointer oldFrontier = chunk->frontier;
  chunk->frontier = newFrontier;

  if (NULL == list)
    return;

  if (oldFrontier <= newFrontier) {
    list->usedSize += (size_t)newFrontier - (size_t)oldFrontier;
  } else {
    list->usedSize -= (size_t)oldFrontier - (size_t)newFrontier;
  }
}

void HM_updateChunkFrontier(HM_chunk chunk, pointer frontier) {
  HM_updateChunkFrontierInList(NULL, chunk, frontier);
}


#endif /* MLTON_GC_INTERNAL_FUNCS */

#if ASSERT
void HM_assertChunkListInvariants(HM_chunkList chunkList) {
  // return;

  /* SAM_NOTE: TODO: checking {size,usedSize} is disabled here because some
   * chunklists track sizes while others do not. (See 50cd7dd and related
   * commits.) It would be a good idea to distinguish these with separate
   * types, and then we can do precise invariants for both. 
   */

  // size_t size = 0;
  // size_t usedSize = 0;
  HM_chunk chunk = chunkList->firstChunk;
  while (NULL != chunk) {
    assert(HM_getChunkStart(chunk) <= chunk->frontier);
    assert(chunk->frontier <= chunk->limit);
    // size += HM_getChunkSize(chunk);
    // usedSize += HM_getChunkUsedSize(chunk);
    if (chunk->nextChunk == NULL) {
      break;
    }
    assert(chunk->nextChunk->prevChunk == chunk);
    chunk = chunk->nextChunk;
  }
  assert(chunkList->lastChunk == chunk);
  // assert(chunkList->size == size);
  // assert(chunkList->usedSize == usedSize);
}
#else
void HM_assertChunkListInvariants(HM_chunkList chunkList) {
  ((void)(chunkList));
}
#endif /* ASSERT */

uint32_t HM_getObjptrDepth(objptr op) {
  return HM_HH_getDepth(HM_getLevelHead(HM_getChunkOf(objptrToPointer(op, NULL))));
}

uint32_t HM_getObjptrDepthPathCompress(objptr op) {
  return HM_HH_getDepth(HM_getLevelHeadPathCompress(HM_getChunkOf(objptrToPointer(op, NULL))));
}

bool listContainsChunk(HM_chunkList list, HM_chunk theChunk)
{
  for (HM_chunk chunk = list->firstChunk;
       chunk != NULL;
       chunk = chunk->nextChunk)
  {
    if (chunk == theChunk) {
      return TRUE;
    }
  }
  return FALSE;
}
