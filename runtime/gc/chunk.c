/* Copyright (C) 2018 Sam Westrick
 * Copyright (C) 2015 Ram Raghunathan.
 *
 * MLton is released under a HPND-style license.
 * See the file MLton-LICENSE for details.
 */

#include "chunk.h"

/* probe-chunk-ring: TEST ONLY, not for merging. Debug runtime only (ASSERT).
 * Logs every chunk-list splice (append, prepend, append of a list, unlink,
 * the CC's unlink) with its thread and caller, in a log of CR_LOG entries;
 * flags a splice of a chunk that is still linked; and, when
 * HM_assertChunkListInvariants finds that a list's links make a ring (the
 * walk that never ended in the `same` hang), prints the ring, the logged
 * splices that touched it or its list, and its own stack, then aborts. */
#if ASSERT
#include <execinfo.h>
#include <dlfcn.h>
enum { CR_APPEND, CR_PREPEND, CR_APPENDLIST, CR_UNLINK, CR_CCUNLINK };
static const char *cr_names[] = {"append", "prepend", "appendList", "unlink", "ccUnlink"};
#define CR_LOG (1u << 18)
#define CR_FRAMES 6
struct cr_entry {
  uint64_t seq;
  void *list, *chunk, *a, *b, *c, *d;
  int op, tid, nframes;
  void *frames[CR_FRAMES];
};
static struct cr_entry cr_log[CR_LOG];
static uint64_t cr_seq = 0;
static int cr_ntid = 0;
static __thread int cr_tid = -1;
static int cr_flags = 0;
static int cr_reported = 0;

static int cr_thread(void) {
  if (cr_tid < 0) cr_tid = __atomic_fetch_add(&cr_ntid, 1, __ATOMIC_SEQ_CST);
  return cr_tid;
}

static void cr_frame(void *addr) {
  Dl_info info;
  if (dladdr(addr, &info) && info.dli_fbase)
    fprintf(stderr, " %p(+0x%lx %s)", addr,
            (unsigned long)((char*)addr - (char*)info.dli_fbase),
            info.dli_sname ? info.dli_sname : "?");
  else
    fprintf(stderr, " %p", addr);
}

/* a, b: the chunk's prev and next before the splice; c, d: list's first and
 * last before (for appendList: list2's first and last). */
static void cr_record(int op, void *list, HM_chunk chunk, void *a, void *b,
                      void *c, void *d) {
  uint64_t seq = __atomic_fetch_add(&cr_seq, 1, __ATOMIC_SEQ_CST) + 1;
  struct cr_entry *e = &cr_log[seq % CR_LOG];
  __atomic_store_n(&e->seq, 0, __ATOMIC_RELAXED);
  e->list = list; e->chunk = chunk; e->a = a; e->b = b; e->c = c; e->d = d;
  e->op = op; e->tid = cr_thread();
  e->nframes = backtrace(e->frames, CR_FRAMES);
  __atomic_store_n(&e->seq, seq, __ATOMIC_RELEASE);
}

static void cr_flag(const char *what, void *list, HM_chunk chunk, void *x) {
  int n = __atomic_fetch_add(&cr_flags, 1, __ATOMIC_SEQ_CST);
  if (n >= 20) return;
  fprintf(stderr, "chunk-ring: FLAG %s: thread %d list %p chunk %p prev %p next %p other %p; at",
          what, cr_thread(), list, (void*)chunk,
          chunk ? (void*)chunk->prevChunk : NULL,
          chunk ? (void*)chunk->nextChunk : NULL, x);
  void *fr[12]; int k = backtrace(fr, 12);
  for (int i = 1; i < k; i++) cr_frame(fr[i]);
  fprintf(stderr, "\n");
}

static bool cr_mentions(struct cr_entry *e, void **ring, size_t n, void *list) {
  if (e->list == list) return TRUE;
  for (size_t i = 0; i < n; i++) {
    void *r = ring[i];
    if (e->chunk == r || e->a == r || e->b == r || e->c == r || e->d == r)
      return TRUE;
  }
  return FALSE;
}

static void cr_ring_report(HM_chunkList list, HM_chunk meet) {
  int expect = 0;
  if (!__atomic_compare_exchange_n(&cr_reported, &expect, 1, FALSE,
                                   __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
    for (;;) sleep(1);  /* another thread is reporting; it aborts */
  }
  enum { MAXR = 4096 };
  static void *ring[MAXR];
  size_t n = 0;
  HM_chunk c = meet;
  do { ring[n++] = c; c = c->nextChunk; } while (c != meet && n < MAXR);
  size_t tail = 0;
  for (c = list->firstChunk; c != NULL && tail < 100000; c = c->nextChunk, tail++) {
    bool on = FALSE;
    for (size_t i = 0; i < n; i++) if (ring[i] == c) { on = TRUE; break; }
    if (on) break;
  }
  bool lastOn = FALSE;
  for (size_t i = 0; i < n; i++) if (ring[i] == list->lastChunk) lastOn = TRUE;
  fprintf(stderr,
    "chunk-ring: RING in list %p (first %p last %p, last %s the ring): %zu chunks on the ring, "
    "%zu before it; seen by thread %d, %lu splices logged\n",
    (void*)list, (void*)list->firstChunk, (void*)list->lastChunk,
    lastOn ? "on" : "not on", n, tail, cr_thread(),
    (unsigned long)__atomic_load_n(&cr_seq, __ATOMIC_SEQ_CST));
  for (size_t i = 0; i < n && i < 64; i++) {
    HM_chunk r = ring[i];
    fprintf(stderr, "chunk-ring:   ring[%zu] %p prev %p next %p levelHead %p used %zu multi %d\n",
            i, (void*)r, (void*)r->prevChunk, (void*)r->nextChunk,
            (void*)r->levelHead, (size_t)(r->frontier - HM_getChunkStart(r)),
            (int)r->mightContainMultipleObjects);
  }
  fprintf(stderr, "chunk-ring: own stack:");
  void *fr[16]; int k = backtrace(fr, 16);
  for (int i = 0; i < k; i++) cr_frame(fr[i]);
  fprintf(stderr, "\n");
  uint64_t top = __atomic_load_n(&cr_seq, __ATOMIC_SEQ_CST);
  uint64_t lo = top > CR_LOG ? top - CR_LOG + 1 : 1;
  int printed = 0;
  for (uint64_t q = lo; q <= top; q++) {
    struct cr_entry *e = &cr_log[q % CR_LOG];
    if (__atomic_load_n(&e->seq, __ATOMIC_ACQUIRE) != q) continue;
    if (!cr_mentions(e, ring, n, list)) continue;
    if (++printed > 400) { fprintf(stderr, "chunk-ring: (more entries cut)\n"); break; }
    fprintf(stderr, "chunk-ring: #%lu (%lu back) t%d %s list %p chunk %p a %p b %p c %p d %p;",
            (unsigned long)q, (unsigned long)(top - q), e->tid, cr_names[e->op],
            e->list, e->chunk, e->a, e->b, e->c, e->d);
    for (int i = 1; i < e->nframes; i++) cr_frame(e->frames[i]);
    fprintf(stderr, "\n");
  }
  fprintf(stderr, "chunk-ring: end of report\n");
  fflush(stderr);
  abort();
}

void CR_logCCUnlink(HM_chunkList list, HM_chunk chunk) {
  cr_record(CR_CCUNLINK, list, chunk, chunk->prevChunk, chunk->nextChunk,
            list->firstChunk, list->lastChunk);
}

/* How much the debug walk does: calls of HM_assertChunkListInvariants, the
 * chunks they step over, the longest list, and the signal handler's entries
 * into a thread's heap (each makes two rounds of walks). Printed at exit. */
static unsigned long cr_walkCalls = 0, cr_walkChunks = 0, cr_walkMax = 0;
static unsigned long cr_handlerEntries = 0;
static int cr_walkRegistered = 0;
static void cr_walk_report(void) {
  fprintf(stderr, "chunk-ring: walks %lu chunks %lu longest %lu handler-entries %lu\n",
          __atomic_load_n(&cr_walkCalls, __ATOMIC_SEQ_CST),
          __atomic_load_n(&cr_walkChunks, __ATOMIC_SEQ_CST),
          __atomic_load_n(&cr_walkMax, __ATOMIC_SEQ_CST),
          __atomic_load_n(&cr_handlerEntries, __ATOMIC_SEQ_CST));
}
static void cr_walk_note(unsigned long steps) {
  int expect = 0;
  if (__atomic_compare_exchange_n(&cr_walkRegistered, &expect, 1, FALSE,
                                  __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
    atexit(cr_walk_report);
  __atomic_fetch_add(&cr_walkCalls, 1, __ATOMIC_RELAXED);
  __atomic_fetch_add(&cr_walkChunks, steps, __ATOMIC_RELAXED);
  unsigned long m = __atomic_load_n(&cr_walkMax, __ATOMIC_RELAXED);
  while (steps > m
         && !__atomic_compare_exchange_n(&cr_walkMax, &m, steps, FALSE,
                                         __ATOMIC_RELAXED, __ATOMIC_RELAXED)) { }
}
void CR_noteHandlerEntry(void) {
  __atomic_fetch_add(&cr_handlerEntries, 1, __ATOMIC_RELAXED);
}
#else
void CR_noteHandlerEntry(void) { }
void CR_logCCUnlink(HM_chunkList list, HM_chunk chunk) {
  ((void)list); ((void)chunk);
}
#endif /* ASSERT: probe-chunk-ring */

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
#if ASSERT /* probe-chunk-ring */
  cr_record(CR_PREPEND, list, chunk, chunk->prevChunk, chunk->nextChunk,
            list->firstChunk, list->lastChunk);
  if (chunk->prevChunk || chunk->nextChunk
      || chunk == list->firstChunk || chunk == list->lastChunk)
    cr_flag("prepend of a linked chunk", list, chunk, list->firstChunk);
#endif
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
#if ASSERT /* probe-chunk-ring */
  cr_record(CR_APPEND, list, chunk, chunk->prevChunk, chunk->nextChunk,
            list->firstChunk, list->lastChunk);
  if (chunk->prevChunk || chunk->nextChunk
      || chunk == list->firstChunk || chunk == list->lastChunk)
    cr_flag("append of a linked chunk", list, chunk, list->lastChunk);
#endif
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
#if ASSERT /* probe-chunk-ring */
  cr_record(CR_UNLINK, list, chunk, chunk->prevChunk, chunk->nextChunk,
            list->firstChunk, list->lastChunk);
#endif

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
  assert(chunk->levelHead != NULL);
  assert(chunk->magic == CHUNK_MAGIC);
  HM_UnionFindNode cursor = chunk->levelHead;
  while (cursor->representative != NULL) {
    cursor = cursor->representative;
  }
  assert(NULL != cursor->payload);
  return cursor->payload;
}

/* Path splitting (Jayanti and Tarjan): point each node at its grandparent
 * with a CAS. A two-pass "find root, then repoint" can create a cycle when
 * another processor links the root meanwhile (linkInto). See #227. */
HM_HierarchicalHeap HM_getLevelHeadPathCompress(HM_chunk chunk) {
  assert(chunk != NULL);
  assert(chunk->levelHead != NULL);
  assert(chunk->magic == CHUNK_MAGIC);

  HM_UnionFindNode start = chunk->levelHead;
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

  if (cursor != start) {
    chunk->levelHead = cursor;
  }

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

#if ASSERT /* probe-chunk-ring */
  cr_record(CR_APPENDLIST, list1, list1->lastChunk, list2,
            list2->firstChunk ? (void*)list2->firstChunk->prevChunk : NULL,
            list2->firstChunk, list2->lastChunk);
  if (list1 == list2)
    cr_flag("append of a list to itself", list1, NULL, list2);
  else if (list2->firstChunk != NULL
           && (list2->firstChunk->prevChunk != NULL
               || list2->firstChunk == list1->firstChunk
               || list2->firstChunk == list1->lastChunk
               || list2->lastChunk == NULL
               || list2->lastChunk->nextChunk != NULL))
    cr_flag("append of a list whose ends are linked", list1, list2->firstChunk, list2);
#endif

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
  HM_chunk crTortoise = chunk;  /* probe-chunk-ring: Brent's cycle test */
  size_t crPower = 1, crLam = 0;
  unsigned long crSteps = 0;
  while (NULL != chunk) {
    crSteps++;
    assert(HM_getChunkStart(chunk) <= chunk->frontier);
    assert(chunk->frontier <= chunk->limit);
    // size += HM_getChunkSize(chunk);
    // usedSize += HM_getChunkUsedSize(chunk);
    if (chunk->nextChunk == NULL) {
      break;
    }
    assert(chunk->nextChunk->prevChunk == chunk);
    chunk = chunk->nextChunk;
    if (chunk == crTortoise) cr_ring_report(chunkList, chunk); /* probe-chunk-ring */
    if (++crLam == crPower) { crTortoise = chunk; crPower *= 2; crLam = 0; }
  }
  cr_walk_note(crSteps); /* probe-chunk-ring */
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
  return HM_getLevelHead(HM_getChunkOf(objptrToPointer(op, NULL)))->depth;
}

uint32_t HM_getObjptrDepthPathCompress(objptr op) {
  return HM_getLevelHeadPathCompress(HM_getChunkOf(objptrToPointer(op, NULL)))->depth;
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
