/* Copyright (C) 2020 Lawrence Wang, Sam Westrick
 *
 * MLton is released under a HPND-style license.
 * See the file MLton-LICENSE for details.
 */

// #define MAX(x, y) ((x) > (y) ? (x) : (y))

#define MAX_FORK_DEPTH 31
#define MAX_PATHS ((unsigned int) 1 << (MAX_FORK_DEPTH))
#define MAX_DEPTH (1 << 27)

#define SYNCH_DEPTHS_BASE ((void *) 0x100000000000)
#define SYNCH_DEPTHS_LEN (sizeof(uint32_t) * (MAX_PATHS))

#ifdef DETECT_ENTANGLEMENT
#if ASSERT
static uint32_t *synch_depths = SYNCH_DEPTHS_BASE;
#endif
#endif


Bool GC_HH_decheckMaxDepth(ARG_USED_FOR_DETECT_ENTANGLEMENT objptr resultRef) {
#ifdef DETECT_ENTANGLEMENT
  uint32_t *r = (uint32_t*)objptrToPointer(resultRef, NULL);
  *r = MAX_FORK_DEPTH;
  return TRUE;
#else
  return FALSE;
#endif
}


#ifdef DETECT_ENTANGLEMENT
void decheckInit(GC_state s) {
#if ASSERT
  /* Anonymous mappings are zero-filled, so the table needs no memset.
   * (A memset here would touch all SYNCH_DEPTHS_LEN bytes, 8 GB with the
   * default MAX_FORK_DEPTH, and make every debug run that large.) */
  if (mmap(SYNCH_DEPTHS_BASE, SYNCH_DEPTHS_LEN, PROT_READ | PROT_WRITE,
          MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, 0, 0) == MAP_FAILED) {
      perror("mmap error");
      exit(-1);
  }
  synch_depths[1] = 0;
#endif

  GC_thread thread = getThreadCurrent(s);
  thread->decheckState.internal.path = 1;
  thread->decheckState.internal.depth = 0;

  // LOG(LM_THREAD, LL_FORCE,
  //   "thread %p got decheckState %lu",
  //   (void*)thread,
  //   thread->decheckState.bits);
}
#else
inline void decheckInit(GC_state s) {
  (void)s;
  return;
}
#endif

static inline unsigned int tree_depth(decheck_tid_t tid) {
  return tid.internal.depth & 0x1f;
}

static inline unsigned int dag_depth(decheck_tid_t tid) {
  return tid.internal.depth >> 5;
}

static inline uint32_t norm_path(decheck_tid_t tid) {
  unsigned int td = tree_depth(tid);
  return tid.internal.path & ((1 << (td+1)) - 1);
}


#ifdef DETECT_ENTANGLEMENT
static inline void decheckSetSyncDepth(GC_thread thread, uint32_t pathLen, uint32_t syncDepth) {
  if (pathLen >= DECHECK_DEPTHS_LEN) {
    DIE("attempted to set syncDepths[%"PRIu32"] := %"PRIu32, pathLen, syncDepth);
  }
  thread->decheckSyncDepths[pathLen] = syncDepth;
}
static inline uint32_t decheckGetSyncDepth(GC_thread thread, uint32_t pathLen) {
  if (pathLen >= DECHECK_DEPTHS_LEN) {
    DIE("attempted to get syncDepths[%"PRIu32"]", pathLen);
  }
  return thread->decheckSyncDepths[pathLen];
}
#endif


#ifdef DETECT_ENTANGLEMENT
/* SAM_NOTE: TODO: implement this in SML and avoid needing to allocate
 * refs just to pass values by destination-passing through the FFI.
 */
void GC_HH_decheckFork(GC_state s, uint64_t *left, uint64_t *right) {
  GC_thread thread = getThreadCurrent(s);
  decheck_tid_t tid = thread->decheckState;
  assert(tid.bits != DECHECK_BOGUS_BITS);
  unsigned int h = tree_depth(tid);
  assert(h < MAX_FORK_DEPTH);

  decheck_tid_t t1;
  t1.internal.path = (tid.internal.path & ~(1 << h)) | (1 << (h+1));
  t1.internal.depth = tid.internal.depth + (1 << 5) + 1;
  *left = t1.bits;

  decheck_tid_t t2;
  t2.internal.path = (tid.internal.path | (1 << h)) | (1 << (h+1));
  t2.internal.depth = tid.internal.depth + (1 << 5) + 1;
  *right = t2.bits;

  assert(tree_depth(t1) == tree_depth(tid)+1);
  assert(tree_depth(t2) == tree_depth(tid)+1);
  assert(dag_depth(t1) == dag_depth(tid)+1);
  assert(dag_depth(t2) == dag_depth(tid)+1);
  assert((norm_path(t1) ^ norm_path(t2)) == (uint32_t)(1 << h));

#if ASSERT
  synch_depths[norm_path(t1)] = dag_depth(t1);
  synch_depths[norm_path(t2)] = dag_depth(t2);
#endif
}
#else
void GC_HH_decheckFork(GC_state s, uint64_t *left, uint64_t *right) {
  (void)s;
  (void)left;
  (void)right;
  return;
}
#endif


#ifdef DETECT_ENTANGLEMENT

void setStateIfBogus(HM_chunk chunk, decheck_tid_t tid) {
  if ((chunk->decheckState).bits == DECHECK_BOGUS_BITS)
  {
    chunk->decheckState = tid;
  }
}

void GC_HH_decheckSetTid(GC_state s, uint64_t bits) {
  decheck_tid_t tid;
  tid.bits = bits;

  GC_thread thread = getThreadCurrent(s);
  thread->decheckState = tid;

  // setStateIfBogus(HM_getChunkOf((pointer)thread), tid);
  // setStateIfBogus(HM_getChunkOf((pointer)thread->stack), tid);

  decheckSetSyncDepth(thread, tree_depth(tid), dag_depth(tid));

  assert(decheckGetSyncDepth(thread, tree_depth(tid)) == synch_depths[norm_path(tid)]);
}
#else
void GC_HH_decheckSetTid(GC_state s, uint64_t bits) {
  (void)s;
  (void)bits;
}
#endif


#ifdef DETECT_ENTANGLEMENT
uint64_t GC_HH_decheckGetTid(GC_state s, objptr threadp) {
  GC_thread thread = threadObjptrToStruct(s, threadp);
  return thread->decheckState.bits;
}
#else
uint64_t GC_HH_decheckGetTid(GC_state s, objptr threadp) {
  (void)s;
  (void)threadp;
  return DECHECK_BOGUS_BITS;
}
#endif


#ifdef DETECT_ENTANGLEMENT
void GC_HH_decheckJoin(GC_state s, uint64_t left, uint64_t right) {
  decheck_tid_t t1;
  t1.bits = left;
  decheck_tid_t t2;
  t2.bits = right;

  assert(tree_depth(t1) == tree_depth(t2));
  assert(tree_depth(t1) >= 1);

  GC_thread thread = getThreadCurrent(s);
  unsigned int td = tree_depth(t1) - 1;
  unsigned int dd = MAX(dag_depth(t1), dag_depth(t2)) + 1;
  assert(dag_depth(t1) == synch_depths[norm_path(t1)]);
  assert(dag_depth(t2) == synch_depths[norm_path(t2)]);
  decheck_tid_t tid;
  tid.internal.path = t1.internal.path | (1 << td);
  tid.internal.depth = (dd << 5) + td;
  thread->decheckState = tid;

  assert(tree_depth(tid) == tree_depth(t1)-1);

#if ASSERT
  synch_depths[norm_path(tid)] = dd;
#endif
  decheckSetSyncDepth(thread, tree_depth(tid), dd);

  assert(decheckGetSyncDepth(thread, tree_depth(tid)) == synch_depths[norm_path(tid)]);
}
#else
void GC_HH_decheckJoin(GC_state s, uint64_t left, uint64_t right) {
  (void)s;
  (void)left;
  (void)right;
  return;
}
#endif


#if ASSERT

static inline int msbPosition(uint32_t x) {
  assert(x != 0);
  int i = 0;
  while (x != 1) {
    x = x >> 1;
    i++;
  }
  return i;
}

static inline int lcaLen(uint32_t p1, uint32_t p2) {
  int i = 0;
  int p1len = msbPosition(p1);
  int p2len = msbPosition(p2);
  int mlen = (p1len < p2len) ? p1len : p2len;
  while (i < mlen && ((p1 & 1) == (p2 & 1))) {
    p1 = p1 >> 1;
    p2 = p2 >> 1;
    i++;
  }
  return i;
}

#endif

/* Very fancy bit hack. Finds the index of one set bit. From
 *   https://graphics.stanford.edu/~seander/bithacks.html#IntegerLogDeBruijn
 * Based on info from the paper:
 *   Using de Bruijn Sequences to Index 1 in a Computer Word
 *   by Charles E. Leiserson, Harald Prokof, and Keith H. Randall.
 */
// static const int DeBruijnBitPosition[32] =
// {
//   0, 1, 28, 2, 29, 14, 24, 3, 30, 22, 20, 15, 25, 17, 4, 8,
//   31, 27, 13, 23, 21, 19, 16, 7, 26, 12, 18, 6, 11, 5, 10, 9
// };
// static inline int bitIndex(uint32_t v) {
//   return DeBruijnBitPosition[(v * 0x077CB531U) >> 27];
// }

// static inline int bitIndex(uint32_t x) {
//   return 31 - __builtin_clz(x);
// }

static inline int bitIndex(uint32_t x) {
  return __builtin_ctz(x);
}

/** The heap depth of the LCA. Recall that heap depths are off-by-one; the
  * "root" of the hierarchy is at depth 1.
  */
int lcaHeapDepth(decheck_tid_t t1, decheck_tid_t t2)
{
  /** This code is copied from isOrdered... */
  uint32_t p1 = norm_path(t1);
  uint32_t p1mask = (1 << tree_depth(t1)) - 1;
  uint32_t p2 = norm_path(t2);
  uint32_t p2mask = (1 << tree_depth(t2)) - 1;
  uint32_t shared_mask = p1mask & p2mask;
  uint32_t shared_upper_bit = shared_mask+1;
  uint32_t x = ((p1 ^ p2) & shared_mask) | shared_upper_bit;
  uint32_t lca_bit = x & -x;
  // uint32_t lca_mask = lca_bit-1;
  int llen = bitIndex(lca_bit);
  if (p1 == p2) {
    return tree_depth(t1) + 1;
  }
  assert(llen == lcaLen(p1, p2));
  return llen+1;
}


#ifdef DETECT_ENTANGLEMENT
bool decheckIsOrdered(GC_thread thread, decheck_tid_t t1)
{
  uint32_t p1 = norm_path(t1);
  uint32_t p1mask = (1 << tree_depth(t1)) - 1;
  uint32_t p2 = norm_path(thread->decheckState);
  uint32_t p2mask = (1 << tree_depth(thread->decheckState)) - 1;

  if (p1 == p2)
    return TRUE;

  uint32_t shared_mask = p1mask & p2mask;
  uint32_t shared_upper_bit = shared_mask+1;

  uint32_t x = ((p1 ^ p2) & shared_mask) | shared_upper_bit;
  uint32_t lca_bit = x & -x;
  uint32_t lca_mask = lca_bit-1;
  int llen = bitIndex(lca_bit);
  assert(llen == lcaLen(p1, p2));

  uint32_t lca_path = (p1 & lca_mask) | (lca_mask + 1);
  assert(lca_path < MAX_PATHS);
  assert(decheckGetSyncDepth(thread, llen) == synch_depths[lca_path]);
  return p1 == lca_path || dag_depth(t1) <= decheckGetSyncDepth(thread, llen);
}
#else
bool decheckIsOrdered(GC_thread thread, decheck_tid_t t1) {
  (void)thread;
  (void)t1;
  return TRUE;
}
#endif

#ifdef DETECT_ENTANGLEMENT

/* An explicit stack of objects still to visit, for the traversals below
 * (make_entangled, and traverseAndCheck in the debug runtime): a recursive
 * traversal of a long immutable structure, e.g. a list, overflows a worker
 * thread's C stack, one call per pointer hop. The stack lives on the C stack
 * while it's small, else on the C heap.
 *
 * A frame is an object to visit, or an object being expanded: its fields are
 * visited one at a time, in the order foreachObjptrInObject visits them.
 * The stack holds one frame per object on the current path, as the recursion
 * did.
 */
struct ME_frame {
  objptr *opp;          /* where the pointer to the object is */
  objptr ptr;           /* the object, as first read */
  pointer cur;          /* expanded: next field or top of the stack frame */
  pointer end;          /* expanded: past the last field or bottom of stack */
  uint32_t unpinDepth;  /* the unpin depth the object must have */
  uint32_t childDepth;  /* expanded: the unpin depth its fields must have */
  union {
    struct {
      uint16_t bytesNonObjptrs;
      uint16_t numObjptrs;
    } object;           /* expanded: layout of the object or sequence element */
    GC_frameIndex frameIndex; /* expanded: layout of the current stack frame */
  } layout;
  uint16_t fieldIndex;  /* expanded: next objptr in this element or frame */
  bool expanded;        /* immutable: its fields are being visited */
  bool addToRemSet;     /* the root of this manage_entangled call */
};

#define ME_INLINE_FRAMES 64

struct ME_stack {
  struct ME_frame *frames;
  size_t size;
  size_t capacity;
  struct ME_frame inlineFrames[ME_INLINE_FRAMES];
};

static void ME_init(struct ME_stack *st) {
  st->frames = st->inlineFrames;
  st->size = 0;
  st->capacity = ME_INLINE_FRAMES;
}

static void ME_free(struct ME_stack *st) {
  if (st->frames != st->inlineFrames)
    free(st->frames);
}

static void ME_push(struct ME_stack *st, struct ME_frame f) {
  if (st->size == st->capacity) {
    size_t newCapacity = 2 * st->capacity;
    struct ME_frame *newFrames =
      (struct ME_frame *) malloc_safe(newCapacity * sizeof(struct ME_frame));
    memcpy(newFrames, st->frames, st->size * sizeof(struct ME_frame));
    if (st->frames != st->inlineFrames)
      free(st->frames);
    st->frames = newFrames;
    st->capacity = newCapacity;
  }
  st->frames[st->size++] = f;
}

static void ME_pushVisit(
  struct ME_stack *st,
  objptr *opp,
  objptr op,
  uint32_t unpinDepth)
{
  struct ME_frame f =
    {.opp = opp, .ptr = op, .cur = NULL, .end = NULL,
     .unpinDepth = unpinDepth, .childDepth = 0,
     .layout = {.object = {.bytesNonObjptrs = 0, .numObjptrs = 0}},
     .fieldIndex = 0, .expanded = false, .addToRemSet = false};
  ME_push(st, f);
}

/* Push f, the object at p, as expanded: its fields are to be visited at
 * childDepth. For a stack, the cursor walks from the top down. A stack isn't
 * expected here: it is reached only through its thread, which has identity,
 * so the traversal stops there. */
static void ME_pushExpanded(
  GC_state s,
  struct ME_stack *st,
  struct ME_frame f,
  pointer p,
  uint32_t childDepth)
{
  GC_objectTypeTag tag;
  uint16_t bytesNonObjptrs, numObjptrs;
  splitHeader(s, getRacyHeader(p), &tag, NULL, &bytesNonObjptrs, &numObjptrs);

  f.expanded = true;
  f.childDepth = childDepth;
  f.layout.object.bytesNonObjptrs = bytesNonObjptrs;
  f.layout.object.numObjptrs = numObjptrs;
  f.fieldIndex = 0;
  f.cur = p;
  f.end = p;
  if (NORMAL_TAG == tag || (WEAK_TAG == tag && 1 == numObjptrs)) {
    f.cur += bytesNonObjptrs;
    f.end = f.cur + numObjptrs * OBJPTR_SIZE;
  }
  else if (SEQUENCE_TAG == tag && numObjptrs > 0) {
    GC_sequenceLength numElements = getSequenceLength(p);
    if (numElements > 0) {
      size_t bytesPerElement = bytesNonObjptrs + numObjptrs * OBJPTR_SIZE;
      f.cur += bytesNonObjptrs;
      f.end += numElements * bytesPerElement;
    }
  }
  else if (STACK_TAG == tag) {
    GC_stack stack = (GC_stack)p;
    assert(stack->used <= stack->reserved);
    f.end = getStackBottom(s, stack);
    f.cur = getStackTop(s, stack);
  }
  ME_push(st, f);
}

/* The next field of an expanded frame that holds an objptr, or NULL when
 * there are no more. Pass on the value that passed isObjptr, as
 * foreachObjptrInObject does. */
static objptr *ME_nextField(GC_state s, struct ME_frame *f, objptr *op) {
  while (f->cur != f->end) {
    objptr *opp;
    if (f->cur < f->end) {
      opp = (objptr *) f->cur;
      f->cur += OBJPTR_SIZE;
      if (++(f->fieldIndex) == f->layout.object.numObjptrs) {
        f->fieldIndex = 0;
        /* Skip the non-pointers only if there is another sequence element. */
        if (f->cur < f->end)
          f->cur += f->layout.object.bytesNonObjptrs;
      }
    }
    else {
      if (0 == f->fieldIndex) {
        GC_returnAddress ret = *(GC_returnAddress *)(f->cur - GC_RETURNADDRESS_SIZE);
        f->layout.frameIndex = getFrameIndexFromReturnAddress(s, ret);
      }
      GC_frameInfo frameInfo = getFrameInfoFromFrameIndex(s, f->layout.frameIndex);
      GC_frameOffsets offsets = frameInfo->offsets;
      pointer bottom = f->cur - frameInfo->size;
      assert(bottom >= f->end);
      if (f->fieldIndex == offsets[0]) {
        f->cur = bottom;
        f->fieldIndex = 0;
        continue;
      }
      opp = (objptr *) (bottom + offsets[++(f->fieldIndex)]);
    }
    objptr value = *opp;
    if (isObjptr(value)) {
      *op = value;
      return opp;
    }
  }
  return NULL;
}

/* Probe (test only, i269-seqprobe): count the objects make_entangled and the
 * debug traverseAndCheck expand, by layout, and check for each object that
 * make_entangled expands that ME_nextField yields exactly the field addresses
 * foreachObjptrInObject visits, in the same order. Counters and checks only;
 * the traversal itself is unchanged. Printed to stderr at exit. */
enum {
  SP_NORMAL, SP_NORMAL_MIXED, SP_WEAK, SP_SEQ_PTRS, SP_SEQ_MIXED,
  SP_SEQ_MULTI, SP_SEQ_EMPTY, SP_SEQ_NOPTRS, SP_STACK, SP_KINDS
};
static const char *SP_names[SP_KINDS] = {
  "normal", "normal-mixed", "weak", "seq-ptrs-only", "seq-mixed",
  "seq-multi-objptr", "seq-empty", "seq-no-objptrs", "stack"
};
static uint64_t SP_me[SP_KINDS];
static uint64_t SP_tc[SP_KINDS];
static uint64_t SP_meSeqFields, SP_meFields, SP_compared, SP_mismatch;
static uint64_t SP_values, SP_valueDiffRaw, SP_valueMismatch;

static int SP_kind(GC_state s, pointer p) {
  GC_objectTypeTag tag;
  uint16_t bnp, nop;
  splitHeader(s, getRacyHeader(p), &tag, NULL, &bnp, &nop);
  if (NORMAL_TAG == tag) return bnp > 0 && nop > 0 ? SP_NORMAL_MIXED : SP_NORMAL;
  if (WEAK_TAG == tag) return SP_WEAK;
  if (STACK_TAG == tag) return SP_STACK;
  if (SEQUENCE_TAG == tag) {
    if (0 == nop) return SP_SEQ_NOPTRS;
    if (0 == getSequenceLength(p)) return SP_SEQ_EMPTY;
    if (nop > 1) return SP_SEQ_MULTI;
    return bnp > 0 ? SP_SEQ_MIXED : SP_SEQ_PTRS;
  }
  return SP_KINDS;
}

static void SP_count(uint64_t *counters, int kind) {
  if (kind < SP_KINDS)
    __atomic_fetch_add(&counters[kind], 1, __ATOMIC_RELAXED);
}

struct SP_list { objptr **a; objptr *v; size_t n, cap; };

static void SP_append(struct SP_list *l, objptr *opp, objptr v) {
  if (l->n == l->cap) {
    l->cap = l->cap ? 2 * l->cap : 64;
    l->a = (objptr **) realloc(l->a, l->cap * sizeof(objptr *));
    l->v = (objptr *) realloc(l->v, l->cap * sizeof(objptr));
    if (NULL == l->a || NULL == l->v) die("seqprobe: out of memory");
  }
  l->a[l->n] = opp;
  l->v[l->n++] = v;
}

static void SP_appendField(
  __attribute__((unused)) GC_state s,
  objptr *opp,
  objptr op,
  void *env)
{
  SP_append((struct SP_list *) env, opp, op);
}

/* f is make_entangled's frame for p, just made by ME_pushExpanded. */
static void SP_checkExpanded(GC_state s, struct ME_frame *f, pointer p) {
  int kind = SP_kind(s, p);
  SP_count(SP_me, kind);
  /* v2 steps stacks with ME_nextField too, so they are compared as well. */

  struct SP_list mine = {NULL, NULL, 0, 0}, theirs = {NULL, NULL, 0, 0};
  struct ME_frame copy = *f;
  objptr *opp;
  objptr v = BOGUS_OBJPTR;
  while (NULL != (opp = ME_nextField(s, &copy, &v)))
    SP_append(&mine, opp, v);
  struct GC_foreachObjptrClosure appendClosure =
    {.fun = SP_appendField, .env = &theirs};
  foreachObjptrInObject(s, p, &trueObjptrPredicateClosure, &appendClosure, FALSE);

  __atomic_fetch_add(&SP_compared, 1, __ATOMIC_RELAXED);
  __atomic_fetch_add(&SP_meFields, mine.n, __ATOMIC_RELAXED);
  if (SP_SEQ_PTRS == kind || SP_SEQ_MIXED == kind || SP_SEQ_MULTI == kind)
    __atomic_fetch_add(&SP_meSeqFields, mine.n, __ATOMIC_RELAXED);

  bool same = mine.n == theirs.n;
  for (size_t i = 0; same && i < mine.n; i++)
    same = mine.a[i] == theirs.a[i];
  /* Values: the same object, after forwarding (a field may be updated to
   * the forwarded copy between the two reads). */
  for (size_t i = 0; same && i < mine.n; i++) {
    __atomic_fetch_add(&SP_values, 1, __ATOMIC_RELAXED);
    if (mine.v[i] == theirs.v[i]) continue;
    __atomic_fetch_add(&SP_valueDiffRaw, 1, __ATOMIC_RELAXED);
    objptr a = mine.v[i], b = theirs.v[i];
    while (hasFwdPtr(objptrToPointer(a, NULL))) a = getFwdPtr(objptrToPointer(a, NULL));
    while (hasFwdPtr(objptrToPointer(b, NULL))) b = getFwdPtr(objptrToPointer(b, NULL));
    if (a != b) {
      __atomic_fetch_add(&SP_valueMismatch, 1, __ATOMIC_RELAXED);
      if (SP_valueMismatch <= 10)
        fprintf(stderr, "seqprobe: VALUE MISMATCH at %p field %zu: %p vs %p\n",
                (void *) p, i, (void *) mine.v[i], (void *) theirs.v[i]);
    }
  }
  if (!same) {
    uint64_t k = __atomic_fetch_add(&SP_mismatch, 1, __ATOMIC_RELAXED);
    if (k < 10) {
      GC_objectTypeTag tag;
      uint16_t bnp, nop;
      splitHeader(s, getRacyHeader(p), &tag, NULL, &bnp, &nop);
      fprintf(stderr,
              "seqprobe: MISMATCH %s at %p: bytesNonObjptrs %u numObjptrs %u"
              " length %llu: cursor %zu fields, foreach %zu\n",
              kind < SP_KINDS ? SP_names[kind] : "?", (void *) p,
              (unsigned) bnp, (unsigned) nop,
              (unsigned long long)
                (SEQUENCE_TAG == tag ? getSequenceLength(p) : 0),
              mine.n, theirs.n);
    }
  }
  free(mine.a); free(mine.v);
  free(theirs.a); free(theirs.v);
}

static __attribute__((destructor)) void SP_report(void) {
  fprintf(stderr, "seqprobe: make_entangled expanded:");
  for (int i = 0; i < SP_KINDS; i++)
    fprintf(stderr, " %s %llu", SP_names[i], (unsigned long long) SP_me[i]);
  fprintf(stderr, "\nseqprobe: make_entangled fields %llu (in sequences %llu);"
          " objects compared with foreachObjptrInObject %llu, mismatches %llu\n",
          (unsigned long long) SP_meFields, (unsigned long long) SP_meSeqFields,
          (unsigned long long) SP_compared, (unsigned long long) SP_mismatch);
  fprintf(stderr, "seqprobe: values compared %llu, differing before forwarding %llu,"
          " differing after forwarding %llu\n",
          (unsigned long long) SP_values, (unsigned long long) SP_valueDiffRaw,
          (unsigned long long) SP_valueMismatch);
  fprintf(stderr, "seqprobe: traverseAndCheck expanded:");
  for (int i = 0; i < SP_KINDS; i++)
    fprintf(stderr, " %s %llu", SP_names[i], (unsigned long long) SP_tc[i]);
  fprintf(stderr, "\n");
}

#if ASSERT
void traverseAndCheck(
  GC_state s,
  objptr *opp,
  objptr op,
  void *rawArgs)
{
  struct ME_stack st;
  ME_init(&st);
  ME_pushVisit(&st, opp, op, *(uint32_t*)rawArgs);

  while (st.size > 0) {
    struct ME_frame *top = &(st.frames[st.size - 1]);
    if (top->expanded) {
      objptr field = BOGUS_OBJPTR;
      objptr *fieldp = ME_nextField(s, top, &field);
      if (NULL == fieldp)
        st.size--;
      else
        ME_pushVisit(&st, fieldp, field, top->childDepth);
      continue;
    }

    struct ME_frame f = st.frames[--st.size];
    objptr obj = f.ptr;
    GC_header header = getHeader(objptrToPointer(obj, NULL));
    pointer p = objptrToPointer (obj, NULL);
    assert (pinType(header) == PIN_ANY);
    assert (!isFwdHeader(header));

    uint32_t requiredUnpinDepth = f.unpinDepth;
    uint32_t actualUnpinDepth = unpinDepthOfH(header);
    uint32_t currentDepth = HM_getObjptrDepth(obj);

    assert (actualUnpinDepth <= requiredUnpinDepth);

    if (currentDepth <= requiredUnpinDepth) {
      /* This object is an ancestor of the current thread, so the object is
       * disentangled from the current thread's perspective. No further checks
       * are required. (If this object is mutable and has a down-pointer, it might
       * be a suspect, but I don't need it to be a suspect for entanglement.)
       */
      continue;
    }
    else if (isMutableH(s, header)) {
      assert (ES_contains(NULL, obj));
    }
    else {
      SP_count(SP_tc, SP_kind(s, p));
      ME_pushExpanded(s, &st, f, p, actualUnpinDepth);
    }
  }

  ME_free(&st);
}
#else
inline void traverseAndCheck(
  __attribute__((unused)) GC_state s,
  __attribute__((unused)) objptr *opp,
  __attribute__((unused)) objptr op,
  __attribute__((unused)) void *rawArgs)
{
  return;
}
#endif

static inline objptr getRacyFwdPtr(pointer p) {
  while (isFwdHeader(getHeader(p))) {
    p = objptrToPointer(getFwdPtr(p), NULL);
  }
  return pointerToObjptr(p, NULL);
}

/* make_entangled's last steps for each object it visits: fix the pointer to
 * the object if it moved, make a mutable object a suspect, and (debug
 * runtime) check. */
static void ME_finish(
  GC_state s,
  struct ME_frame *f,
  objptr ptr,
  objptr new_ptr,
  bool mutable)
{
  assert(!hasFwdPtr(objptrToPointer(new_ptr, NULL)));
  assert(isPinned(new_ptr));

  if (ptr != new_ptr) {
    // Help LGC move along--because this reader might traverse this pointer
    // and it shouldn't see the forwarded one
    assert(hasFwdPtr(objptrToPointer(ptr, NULL)));
    *(f->opp) = new_ptr;
  }

  if (mutable && !ES_contains(NULL, new_ptr)) {
    HM_HierarchicalHeap lcaHeap =
      HM_HH_getHeapAtDepth(s, getThreadCurrent(s), f->unpinDepth);
    ES_add(s, HM_HH_getSuspects(lcaHeap), new_ptr);
    assert(ES_contains(NULL, new_ptr));
  }

  uint32_t requiredUnpinDepth = f->unpinDepth;
  traverseAndCheck(s, &new_ptr, new_ptr, &requiredUnpinDepth);

  assert (!mutable || ES_contains(NULL, new_ptr));
}

/* make_entangled pins everything reachable from an entangled object, up to
 * mutable objects and objects that are already pinned deeply enough. An
 * immutable object is pinned only after everything reachable from it is,
 * since a reader that finds it pinned doesn't look further.
 *
 * The traversal keeps its pending objects in an explicit stack (ME_stack),
 * not on the C stack. It visits the objects in the order the recursion did,
 * with the same unpin depths, and holds one frame per object on the current
 * path.
 *
 * Not inlined: its stack's inline frames would make manage_entangled's own
 * frame about 3 KiB on every call, including the calls that return early.
 */
static __attribute__((noinline)) void make_entangled(
  GC_state s,
  objptr *rootp,
  struct ManageEntangledArgs *mea)
{
  struct ME_stack st;
  ME_init(&st);
  ME_pushVisit(&st, rootp, *rootp, mea->unpinDepth);
  st.frames[0].addToRemSet = mea->firstCall;

  while (st.size > 0) {
    struct ME_frame *top = &(st.frames[st.size - 1]);
    bool headerChange = false, pinChange = false;
    objptr new_ptr;

    if (top->expanded) {
      objptr field = BOGUS_OBJPTR;
      objptr *fieldp = ME_nextField(s, top, &field);
      if (NULL != fieldp) {
        ME_pushVisit(&st, fieldp, field, top->childDepth);
        continue;
      }

      /* Everything reachable from this immutable object is pinned. */
      struct ME_frame f = st.frames[--st.size];
      objptr ptr = f.ptr;
      HM_chunk chunk = HM_getChunkOf(objptrToPointer(ptr, NULL));
      new_ptr = pinObjectInfo(s, ptr, f.unpinDepth, PIN_ANY, &headerChange, &pinChange);
      assert(pinType(getHeader(objptrToPointer(new_ptr, NULL))) == PIN_ANY);
      if (pinChange && f.addToRemSet) {
        struct HM_remembered remElem_ = {.object = new_ptr, .from = BOGUS_OBJPTR};
        HM_HH_rememberAtLevel(s, HM_getLevelHead(chunk), &(remElem_), true);
        assert (HM_HH_getDepth(HM_getLevelHead(chunk)) != 1);
      }
      ME_finish(s, &f, ptr, new_ptr, false);
      continue;
    }

    struct ME_frame f = st.frames[--st.size];
    objptr ptr = f.ptr;
    pointer p_ptr = objptrToPointer(ptr, NULL);
    HM_chunk chunk = HM_getChunkOf(p_ptr);
    GC_header header = getRacyHeader(p_ptr);
    assert(!isFwdHeader(header));
    bool mutable = isMutableH(s, header);

    if (pinType(header) != PIN_ANY || unpinDepthOfH(header) > f.unpinDepth) {
      if (mutable) {
        new_ptr = pinObjectInfo(s, ptr, f.unpinDepth, PIN_ANY, &headerChange, &pinChange);
        if (pinChange && f.addToRemSet) {
          struct HM_remembered remElem_ = {.object = new_ptr, .from = BOGUS_OBJPTR};
          HM_HH_rememberAtLevel(s, HM_getLevelHead(chunk), &(remElem_), true);
          assert (HM_HH_getDepth(HM_getLevelHead(chunk)) != 1);
        }
        ME_finish(s, &f, ptr, new_ptr, true);
      }
      else {
        /* Pin the fields first, then (when this frame has no more fields)
         * the object. The unpin depth of what's reachable may be smaller. */
        size_t spIndex = st.size;
        ME_pushExpanded(s, &st, f, p_ptr,
                        pinType(header) == PIN_NONE
                        ? f.unpinDepth
                        : min(f.unpinDepth, unpinDepthOfH(header)));
        SP_checkExpanded(s, &(st.frames[spIndex]), p_ptr);
      }
    }
    else {
      new_ptr = getRacyFwdPtr(p_ptr);
      ME_finish(s, &f, ptr, new_ptr, mutable);
    }
  }

  ME_free(&st);
}


objptr manage_entangled(
  GC_state s,
  objptr ptr,
  decheck_tid_t reader)
{

  // GC_thread thread = getThreadCurrent(s);
  // decheck_tid_t tid = thread->decheckState;
  HM_chunk chunk = HM_getChunkOf(objptrToPointer(ptr, NULL));
  decheck_tid_t allocator = chunk->decheckState;

  if (!s->controls->manageEntanglement && false)
  {
    printf("Entanglement detected: object at %p\n", (void *)ptr);
    printf("Allocator tree depth: %d\n", tree_depth(allocator));
    printf("Allocator path: 0x%x\n", allocator.internal.path);
    printf("Allocator dag depth: %d\n", dag_depth(allocator));
    printf("Reader tree depth: %d\n", tree_depth(allocator));
    printf("Reader path: 0x%x\n", allocator.internal.path);
    printf("Reader dag depth: %d\n", dag_depth(allocator));
    exit(-1);
  }

  uint32_t unpinDepth = lcaHeapDepth(reader, allocator);
  GC_header header = getHeader(objptrToPointer (ptr, NULL));


  uint32_t current_ud = unpinDepthOfH(header);
  enum PinType current_pt = pinType(header);
  bool manage = isFwdHeader(header) ||
    current_pt != PIN_ANY ||
    current_ud > unpinDepth;

  if (current_pt != PIN_NONE && current_ud == 0)
  {
    return ptr;
  }

  if (manage) {
    uint32_t newUnpinDepth = current_pt == PIN_NONE ? unpinDepth : min(current_ud, unpinDepth);
    struct ManageEntangledArgs mea = {
      .reader = reader,
      .root = allocator,
      .unpinDepth = newUnpinDepth,
      .firstCall = !(current_pt == PIN_DOWN && current_ud == 1)
    };
    Trace0(EVENT_MANAGE_ENTANGLED_ENTER);
    make_entangled(s, &ptr, &mea);
    Trace0(EVENT_MANAGE_ENTANGLED_LEAVE);

    uint32_t requiredUnpinDepth = newUnpinDepth;
    traverseAndCheck(s, &ptr, ptr, &requiredUnpinDepth);
  }
  else {
    if (isMutableH(s, header) && !ES_contains(NULL, ptr)) {
      HM_HierarchicalHeap lcaHeap = HM_HH_getHeapAtDepth(s, getThreadCurrent(s), unpinDepth);
      ES_add(s, HM_HH_getSuspects(lcaHeap), ptr);
      assert(ES_contains(NULL, ptr));
    }

    uint32_t requiredUnpinDepth = unpinDepth;
    traverseAndCheck(s, &ptr, ptr, &requiredUnpinDepth);
  }


  return ptr;
  // GC_header header = getRacyHeader(objptrToPointer(ptr, NULL));
  // bool mutable = isMutableH(s, header);
  // bool headerChange = false, pinChange = false;
  // objptr new_ptr = ptr;
  // if (pinType(header) != PIN_ANY || unpinDepthOfH(header) > unpinDepth)
  // {
  //   if (mutable)
  //   {
  //     new_ptr = pinObjectInfo(ptr, unpinDepth, PIN_ANY, &headerChange, &pinChange);
  //     if (!ES_contains(NULL, new_ptr)) {
  //       HM_HierarchicalHeap lcaHeap = HM_HH_getHeapAtDepth(s, thread, unpinDepth);
  //       ES_add(s, HM_HH_getSuspects(lcaHeap), new_ptr);
  //     }
  //   }
  //   else
  //   {
  //     struct GC_foreachObjptrClosure emanageClosure =
  //         {.fun = manage_entangled, .env = NULL};
  //     foreachObjptrInObject(s, ptr, &trueObjptrPredicateClosure, &emanageClosure, FALSE);
  //     new_ptr = pinObjectInfo(ptr, unpinDepth, PIN_ANY, &headerChange, &pinChange);
  //   }
  //   if (pinChange)
  //   {
  //     struct HM_remembered remElem_ = {.object = new_ptr, .from = BOGUS_OBJPTR};
  //     HM_HH_rememberAtLevel(s, HM_getLevelHeadPathCompress(chunk), &(remElem_), true);
  //   }
  // }
  // else
  // {
  //   if (!mutable)
  //   {
  //     traverseAndCheck(s, &new_ptr, new_ptr, NULL);
  //   }
  // }

  // traverseAndCheck(s, &new_ptr, new_ptr, NULL);
  // return new_ptr;
}

#else
objptr manage_entangled(GC_state s, objptr ptr, decheck_tid_t reader) {
  (void)s;
  (void)ptr;
  (void)reader;
  return ptr;
}
#endif

#ifdef DETECT_ENTANGLEMENT

bool decheck(GC_state s, objptr ptr) {
  if (!s->controls->manageEntanglement) {
    return true;
  }
  GC_thread thread = getThreadCurrent(s);
  if (thread == NULL)
      return true;
  decheck_tid_t tid = thread->decheckState;
  if (tid.bits == DECHECK_BOGUS_BITS)
      return true;
  if (!isObjptr(ptr))
      return true;
  HM_chunk chunk = HM_getChunkOf(objptrToPointer(ptr, NULL));
  if (chunk == NULL)
      return true;
  decheck_tid_t allocator = chunk->decheckState;
  if (allocator.bits == DECHECK_BOGUS_BITS) {
      // assert (false);
    return true;
  }
  if (decheckIsOrdered(thread, allocator))
      return true;

  return false;
}
#else
bool decheck(GC_state s, objptr ptr)
{
  (void)s;
  (void)ptr;
  return true;
}
#endif


#ifdef DETECT_ENTANGLEMENT
void GC_HH_copySyncDepthsFromThread(GC_state s, objptr fromThreadp, objptr toThreadp, uint32_t stealDepth) {
  if (stealDepth > DECHECK_DEPTHS_LEN) {
    DIE("attempted to copy sync depths up to %"PRIu32, stealDepth);
  }

  GC_thread fromThread = threadObjptrToStruct(s, fromThreadp);
  GC_thread toThread = threadObjptrToStruct(s, toThreadp);

  uint32_t* from = &(fromThread->decheckSyncDepths[0]);
  uint32_t* to = &(toThread->decheckSyncDepths[0]);

  /* SAM_NOTE: TODO:
   *
   * I thought it should be possible to just do the first
   * few items, i.e.
   *   memcpy(to, from, stealDepth * sizeof(uint32_t))
   * but this trips the assertions that the thread-local syncDepths match
   * the global syncDepths?? Not sure what's going on.
   *
   * It's safe to copy the whole thing, so I'll do that as a bandaid for
   * now. But really should figure out what's going on here. Some sort of
   * off-by-one error...
   */
  memcpy(to, from, DECHECK_DEPTHS_LEN * sizeof(uint32_t));
}

#else
void GC_HH_copySyncDepthsFromThread(GC_state s, objptr fromThreadp, objptr toThreadp, uint32_t stealDepth) {
  (void)s;
  (void)fromThreadp;
  (void)toThreadp;
  (void)stealDepth;
  return;
}
#endif

