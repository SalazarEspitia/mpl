/* probe-f1-cas: MEASUREMENT ONLY. Not for merging.
 *
 * Classifies every ML compare-and-swap on a pointer field (RefP_cas and
 * ArrayP_cas in include/c-chunk.h) by what the hardware swap found, and what
 * Assignable_decheckObjptr made of it. Finding F1 (mpl-gc,
 * notes/investigations/fork43-lgc-writeback-proof.md, section 6): a local
 * collection forwards A to A' and has not yet written A' back into the field;
 * a task read the field through the read barrier (got A'), swaps expecting
 * A'; the field holds A, the hardware swap fails and finds A;
 * Assignable_decheckObjptr follows A's forwarding pointer and returns A',
 * which equals the expected value, so the ML code takes the swap as done.
 *
 * Headers are read with getHeader (one word, no following): getRacyHeader
 * follows forwarding pointers itself, so the first version of this probe
 * (ec1c00a48) never saw a forwarded header.
 *
 * Nothing here changes what the swap does or returns: it reads headers before
 * calling Assignable_decheckObjptr, which it then calls exactly as the
 * unprobed code does, counts, and prints.
 *
 * Per kind (0 = RefP, 1 = ArrayP), with x the expected value, res the value
 * the hardware swap found and ret = Assignable_decheckObjptr(res):
 *   ok              res == x: the swap was done.
 *   okRetNotX       (also counted in ok) res == x but ret != x: the swap was
 *                   done and the ML code takes it as refused (the review's
 *                   C2: x a stale address the barrier didn't manage).
 *   claimFwdToX     res != x, ret == x, and res's forwarding chain reaches x
 *                   (F1's interleaving: the field holds an older copy of x).
 *   claimOther      res != x, ret == x, any other way.
 *   refXFwdToRes    ret != x, and x's forwarding chain reaches res: the
 *                   caller holds a stale address, the field already holds
 *                   the new copy.
 *   refXFwdOther    ret != x, x forwarded, its chain doesn't reach res.
 *   refResFwd       ret != x, x not forwarded, res forwarded.
 *   refPlain        ret != x, neither forwarded: a different value.
 * Extra counts on the refused cases:
 *   refRetIsRes     ret == res (Assignable_decheckObjptr returned res as is).
 *   refDstNotSusp   the destination is not a suspect (ES_contains false), so
 *                   neither the read barrier nor Assignable_decheckObjptr
 *                   managed anything.
 *   refXPinned      x not forwarded and pinned.
 *
 * Probe_f1Report(round) prints the counts since the last report (ArrayP and
 * RefP on one line each) and logs; the totals are printed at exit.
 */

enum {
  PF_OK,
  PF_CLAIM_FWD_TO_X,
  PF_CLAIM_OTHER,
  PF_REF_XFWD_TO_RES,
  PF_REF_XFWD_OTHER,
  PF_REF_RESFWD,
  PF_REF_PLAIN,
  PF_REF_RET_IS_RES,
  PF_REF_DST_NOT_SUSP,
  PF_REF_X_PINNED,
  PF_OK_RET_NOT_X,
  PF_N
};

static const char *probe_f1_names[PF_N] = {
  "ok", "claimFwdToX", "claimOther",
  "refXFwdToRes", "refXFwdOther", "refResFwd", "refPlain",
  "refRetIsRes", "refDstNotSusp", "refXPinned", "okRetNotX"
};

static uint64_t probe_f1_count[2][PF_N];
static uint64_t probe_f1_last[2][PF_N];
#define PF_LOGMAX 40
static uint64_t probe_f1_nlog;

static inline void probe_f1_bump(int kind, int k) {
  __atomic_fetch_add(&probe_f1_count[kind][k], 1, __ATOMIC_RELAXED);
}

/* Does op's forwarding chain (at most 4 steps) reach target? */
static bool probe_f1_chainReaches(objptr op, objptr target) {
  for (int i = 0; i < 4; i++) {
    if (!isObjptr(op)) return FALSE;
    GC_header h = getHeader(objptrToPointer(op, NULL));
    if (!isFwdHeader(h)) return FALSE;
    op = (objptr)h;
    if (op == target) return TRUE;
  }
  return FALSE;
}

static bool probe_f1_isFwd(objptr op) {
  return isObjptr(op) && isFwdHeader(getHeader(objptrToPointer(op, NULL)));
}

objptr Probe_f1Cas(GC_state s, objptr dst, objptr x, objptr res, uint32_t kind) {
  if (res == x) {
    probe_f1_bump(kind, PF_OK);
    objptr r = Assignable_decheckObjptr(s, dst, res);
    if (r != x) {
      probe_f1_bump(kind, PF_OK_RET_NOT_X);
      uint64_t n = __atomic_fetch_add(&probe_f1_nlog, 1, __ATOMIC_RELAXED);
      if (n < PF_LOGMAX)
        fprintf(stderr, "PF1LOG %s okRetNotX dst=" FMTOBJPTR " x=" FMTOBJPTR " ret=" FMTOBJPTR " proc=%d\n",
                kind ? "ArrayP" : "RefP", dst, x, r, s->procNumber);
    }
    return r;
  }
  /* read the headers first: Assignable_decheckObjptr may pin */
  bool xFwd = probe_f1_isFwd(x);
  bool resFwd = probe_f1_isFwd(res);
  bool resToX = resFwd && probe_f1_chainReaches(res, x);
  bool xToRes = xFwd && probe_f1_chainReaches(x, res);
  bool xPinned = isObjptr(x) && !xFwd
    && pinType(getHeader(objptrToPointer(x, NULL))) != PIN_NONE;
  bool dstSusp = ES_contains(NULL, dst);
  uint32_t dstDepth = HM_getObjptrDepth(dst);

  objptr ret = Assignable_decheckObjptr(s, dst, res);

  int k;
  if (ret == x) {
    k = resToX ? PF_CLAIM_FWD_TO_X : PF_CLAIM_OTHER;
  } else {
    k = xToRes ? PF_REF_XFWD_TO_RES
      : xFwd ? PF_REF_XFWD_OTHER
      : resFwd ? PF_REF_RESFWD
      : PF_REF_PLAIN;
    if (ret == res) probe_f1_bump(kind, PF_REF_RET_IS_RES);
    if (!dstSusp) probe_f1_bump(kind, PF_REF_DST_NOT_SUSP);
    if (xPinned) probe_f1_bump(kind, PF_REF_X_PINNED);
  }
  probe_f1_bump(kind, k);

  if (k != PF_CLAIM_FWD_TO_X || kind == 0) {
    uint64_t n = __atomic_fetch_add(&probe_f1_nlog, 1, __ATOMIC_RELAXED);
    if (n < PF_LOGMAX)
      fprintf(stderr,
              "PF1LOG %s %s dst=" FMTOBJPTR " dstDepth=%u dstSusp=%d x=" FMTOBJPTR
              " xFwd=%d xPinned=%d xDepth=%u res=" FMTOBJPTR " resFwd=%d ret=" FMTOBJPTR
              " thrDepth=%u proc=%d\n",
              kind ? "ArrayP" : "RefP", probe_f1_names[k], dst, dstDepth, (int)dstSusp,
              x, (int)xFwd, (int)xPinned,
              (isObjptr(x) && !xFwd) ? HM_getObjptrDepth(x) : 0,
              res, (int)resFwd, ret,
              HM_HH_getDepth(getThreadCurrent(s)->hierarchicalHeap), s->procNumber);
  }
  return ret;
}

static void probe_f1_print(const char *what, uint64_t (*c)[PF_N], int kind) {
  fprintf(stderr, "PF1 %s %s", what, kind ? "ArrayP" : "RefP");
  for (int k = 0; k < PF_N; k++)
    fprintf(stderr, " %s=%" PRIu64, probe_f1_names[k], c[kind][k]);
  fprintf(stderr, "\n");
}

void Probe_f1Report(int32_t round) {
  uint64_t d[2][PF_N];
  for (int kind = 0; kind < 2; kind++)
    for (int k = 0; k < PF_N; k++) {
      uint64_t v = __atomic_load_n(&probe_f1_count[kind][k], __ATOMIC_RELAXED);
      d[kind][k] = v - probe_f1_last[kind][k];
      probe_f1_last[kind][k] = v;
    }
  char what[32];
  snprintf(what, sizeof what, "round %d", (int)round);
  probe_f1_print(what, d, 1);
  probe_f1_print(what, d, 0);
}

__attribute__((destructor))
static void probe_f1_atExit(void) {
  probe_f1_print("total", probe_f1_count, 1);
  probe_f1_print("total", probe_f1_count, 0);
}
