/* Copyright (C) 2021 Sam Westrick
 *
 * MLton is released under a HPND-style license.
 * See the file MLton-LICENSE for details.
 */

/** Block allocator, inspired by Hoard [1]. Each block is one page.
  *
  * [1] Emery D. Berger, Kathryn S. McKinley, Robert D. Blumofe, and
  * Paul R. Wilson. Hoard: A Scalable Memory Allocator for Multithreaded
  * Applications. ASPLOS 2000.
  */
#include <stdatomic.h>

#ifndef BLOCK_ALLOCATOR_H_
#define BLOCK_ALLOCATOR_H_

#if (defined (MLTON_GC_INTERNAL_TYPES))

/** How many blocks a processor's allocator may allocate or free before it
  * adds them to the shared count of blocks in use. */
#define BLOCKS_IN_USE_BATCH 32

enum BlockPurpose {
  BLOCK_FOR_HEAP_CHUNK,
  BLOCK_FOR_REMEMBERED_SET,
  BLOCK_FOR_FORGOTTEN_SET,
  BLOCK_FOR_HH_ALLOCATOR,
  BLOCK_FOR_UF_ALLOCATOR,
  BLOCK_FOR_GC_WORKLIST,
  BLOCK_FOR_SUSPECTS,
  BLOCK_FOR_EBR,
  BLOCK_FOR_UNKNOWN_PURPOSE,
  NUM_BLOCK_PURPOSES /** Hack to know statically how many there are. Make sure
                       * this comes last in the list. */
};

/** This is used for debugging, to write info about freed blocks when
  * s->controls->debugKeepFreedBlocks is enabled.
  *
  * A function of this type should write info into infoBuffer[0..bufferLen].
  * Then when debugging with gdb, if we find that a freed block is being
  * accessed, we can look at the info string.
  */
typedef void (*writeFreedBlockInfoFn)(
  GC_state s,
  char* infoBuffer,
  size_t bufferLen,
  void* env);

typedef struct writeFreedBlockInfoFnClosure {
  writeFreedBlockInfoFn fun;
  void* env;
} *writeFreedBlockInfoFnClosure;

struct SuperBlock;

typedef struct DebugKeptFreeBlock {
  uint64_t magic;
  size_t blockIdxInGroup;
  size_t numBlocksInGroup;
  char* infoBuffer;
  size_t infoBufferLen;
} *DebugKeptFreeBlock;

/** Free blocks are used to the store the freelist. */
typedef struct FreeBlock {
  _Atomic(struct FreeBlock *)nextFree; // atomic pointer to FreeBlock
  struct SuperBlock *container;
  enum BlockPurpose purpose;
} *FreeBlock;


struct BlockAllocator;
struct GlobalBlockAllocator;


typedef struct SuperBlock {

  struct BlockAllocator *owner;

  /** Superblocks only allocate in groups of 2^sizeClass contiguous blocks.
    * E.g. sizeClass == 2 means that blocks are allocated in groups of 4:
    *   {1 2 3 4}  {5 6 7 8}  {9 10 11 12} ...
    * In the freeFlags and freeList, the only block-ids you will see are
    * the starting block-ids (1, 5, 9, etc in the above example)
    */
  int sizeClass;

  /** Number of blocks in this superblock that are currently free. For example
    * When we perform an alloction in this superblock, we do:
    *   numBlocksFree -= 2^sizeClass;
    */
  int numBlocksFree;

  /** The freelist is LIFO, for caching/efficiency. */
  FreeBlock firstFree;

  /** The barrier between free blocks and unused space in the rest of the
    * superblock. The frontier will always be aligned at a valid start for
    * a freeblock, according to the size-class. The benefit of doing it
    * this way is that we can change the size-class of a completely empty
    * superblock in O(1)... it doesn't depend on the superblock size.
    */
  pointer frontier;

  /** Each fullness group within a size-class is a doubly-linked list. */
  struct SuperBlock *nextSuperBlock;
  struct SuperBlock *prevSuperBlock;

  /** For sanity checks. */
  uint32_t magic;

} *SuperBlock;


typedef struct SuperBlockList {
  SuperBlock firstSuperBlock;
} *SuperBlockList;


/** Megablocks are really big, and are managed specially in the global block
  * allocator. */
typedef struct MegaBlock {
  struct MegaBlock *nextMegaBlock;
  size_t numBlocks;
  enum BlockPurpose purpose;
} *MegaBlock;


typedef struct MegaBlockList {
  MegaBlock firstMegaBlock;
} *MegaBlockList;


/** num groups is one less, because we handle COMPLETELY_EMPTY specially. */
#define NUM_FULLNESS_GROUPS 4
enum FullnessGroup {
  COMPLETELY_FULL = 0,
  NEARLY_FULL = 1,
  SOMEWHAT_FULL = 2,
  NEARLY_EMPTY = 3,
  COMPLETELY_EMPTY = 4
};

typedef struct SubBlocks {
  struct SuperBlockList *sizeClassFullnessGroup;
  struct SuperBlockList completelyEmptyGroup;
  _Atomic(struct FreeBlock *)firstFreedByOther;
} SubBlocks;

typedef struct BlockAllocator {
  size_t numBlocksMapped;
  size_t numBlocksReleased;
  size_t numBlocksAllocated[NUM_BLOCK_PURPOSES];
  size_t numBlocksFreed[NUM_BLOCK_PURPOSES];

  /** Blocks allocated minus blocks freed here since this allocator last
    * added its count to the global allocator's numBlocksInUse, which it does
    * once this reaches BLOCKS_IN_USE_BATCH either way. */
  long unpublishedBlocks;

  /** There are 3 fullness groups in each size class:
    *   0 is completely full, i.e. no free blocks available
    *   1 is nearly full, i.e. at least 1-emptinessFraction in use
    *   2 is neither nearly full nor nearly empty
    *   3 is nearly empty, i.e. less than emptinessFraction in use
    */
  SubBlocks shared;

} *BlockAllocator;


typedef struct GlobalBlockAllocator {
  atomic_size_t numBlocksMapped;
  atomic_size_t numBlocksReleased;
  atomic_size_t numBlocksAllocated[NUM_BLOCK_PURPOSES];
  atomic_size_t numBlocksFreed[NUM_BLOCK_PURPOSES];

  /** Blocks in use, as the processors have reported them in batches (see
    * unpublishedBlocks), plus megablocks, which are added directly.
    *
    * What is counted: a block is in use from when its allocator records it
    * until it records its free. A superblock's block is recorded by its
    * owner (noteBlocksInUse) right after taking it and right after giving
    * it back; a block freed by another processor counts until its owner
    * takes it back. A megablock is recorded after it is taken (from its
    * list or from mmap) and until just before it is given back (to its list
    * or to the system). So no block is counted while another processor can
    * take it, and none is counted twice.
    *
    * numBlocksInUse is within numberOfProcs * (BLOCKS_IN_USE_BATCH - 1)
    * blocks of that count, either way, and maxBlocksInUse, the most it has
    * been, within the same of its peak. The recorded count differs from the
    * blocks actually held only while an allocation or a free is under way:
    * by up to one superblock size class (2^(superblockThreshold-1) blocks)
    * per processor, either way, and a megablock being taken or freed is
    * left out of it, never counted extra. */
  atomic_size_t numBlocksInUse;
  atomic_size_t maxBlocksInUse;

  SubBlocks shared;

  struct MegaBlockList *megaBlockSizeClass;
  pthread_mutex_t megaBlockLock;
} *GlobalBlockAllocator;


typedef struct Blocks {
  SuperBlock container;
  size_t numBlocks;
  enum BlockPurpose purpose;
} *Blocks;

#else

struct BlockAllocator;
struct GlobalBlockAllocator;
typedef struct BlockAllocator * BlockAllocator;
typedef struct GlobalBlockAllocator * GlobalBlockAllocator;

#endif // MLTON_GC_INTERNAL_TYPES



#if (defined (MLTON_GC_INTERNAL_FUNCS))

GlobalBlockAllocator initGlobalBlockAllocator(GC_state s);
void initLocalBlockAllocator(GC_state s, GlobalBlockAllocator globalAllocator);

/** Get a pointer to the start of some number of free contiguous blocks. */
Blocks allocateBlocks(GC_state s, size_t numBlocks);

Blocks allocateBlocksWithPurpose(GC_state s, size_t numBlocks, enum BlockPurpose purpose);

/** Free a group of contiguous blocks. */
void freeBlocks(GC_state s, Blocks bs, writeFreedBlockInfoFnClosure f);


/** populate:
  *   *numBlocks := current total number of blocks mmap'ed
  *   blocksAllocated[p] := cumulative number of blocks allocated for purpose `p`
  *   blocksFreed[p] := cumulative number of blocks freed for purpose `p`
  *
  * The `blocksAllocated` and `blocksFreed` arrays must have length `NUM_BLOCK_PURPOSES`
  */
void queryCurrentBlockUsage(
  GC_state s,
  size_t *numBlocksMapped,
  size_t *numGlobalBlocksMapped,
  size_t *numBlocksReleased,
  size_t *numGlobalBlocksReleased,
  size_t *blocksAllocated,
  size_t *blocksFreed);

/** The number of blocks handed out (for any purpose) and not yet given
  * back, summed over every processor's allocator and the global one. It
  * reads the other processors' counters without stopping them, so it's a
  * snapshot of a moving value. Blocks freed by a processor other than their
  * owner count as in use until the owner takes them back.
  */
size_t queryBlocksInUse(GC_state s);

/** The number of blocks mapped from the system and not yet released, not
  * counting each superblock's header block. */
size_t queryBlocksMapped(GC_state s);

/** The most blocks in use so far (maxBlocksInUse): within
  * numberOfProcs * (BLOCKS_IN_USE_BATCH - 1) blocks of the peak of the
  * blocks as their allocators record them; see numBlocksInUse. */
size_t queryMaxBlocksInUse(GC_state s);

Sampler newBlockUsageSampler(GC_state s);

#endif

#endif // BLOCK_ALLOCATOR_H_
