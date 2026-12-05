#include "processor.h"

#include <pthread.h>

/***************************/
/* Static Global Variables */
/***************************/
/* variables used in processor initialization */
static volatile bool Proc_beginInit = FALSE;
static volatile uint32_t Proc_initializedCount = 0;

/************************/
/* Function definitions */
/************************/

int32_t Proc_processorNumber (GC_state s) {
  return s->procNumber;
}

void Proc_waitForInitialization (GC_state s) {
  /* A processor that waits here holds no pointer to a heap record, so it is
   * quiescent for the reclamation of heap records (hhEBR). Without this its
   * announcement would stay at epoch 0, the epoch could not advance, and
   * the heap records that the collections before the scheduler's boot
   * retire (one for each collection of the root heap) would not be freed
   * until the boot; never, in a program without the scheduler. */
  HH_EBR_enterQuiescentState(s);

  size_t pcounter = 0;
  /* Acquire: pairs with the release in Proc_signalInitialization, so the
   * increment below sees Proc_initializedCount = 1. */
  while (!__atomic_load_n (&Proc_beginInit, __ATOMIC_ACQUIRE)) {
    GC_MayTerminateThreadRarely(s, &pcounter);
  }

  __sync_add_and_fetch (&Proc_initializedCount, 1);

  while (!Proc_isInitialized (s)) {
    GC_MayTerminateThreadRarely(s, &pcounter);
  }

  /* Announce the current epoch before running any SML code. The fence
   * makes the announcement visible to the other processors before this one
   * reads its first pointer to a heap record. */
  HH_EBR_leaveQuiescentState(s);
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

void Proc_signalInitialization (GC_state s) {
  Proc_initializedCount = 1;
  /* Release: a processor that sees Proc_beginInit also sees the count of 1.
   * With two plain stores, a weakly ordered processor (Arm) may make the
   * flag visible first; a waiter could then increment from 0 and lose its
   * increment to the store of 1, and the count would never reach
   * numberOfProcs. */
  __atomic_store_n (&Proc_beginInit, TRUE, __ATOMIC_RELEASE);

  while (!Proc_isInitialized (s)) { }
}

bool Proc_isInitialized (GC_state s) {
  /* Acquire: pairs with the increments (__sync_add_and_fetch, a full
   * barrier), so a processor that sees the full count also sees what each
   * waiting processor wrote before its increment. */
  return __atomic_load_n (&Proc_initializedCount, __ATOMIC_ACQUIRE)
         == s->numberOfProcs;
}
