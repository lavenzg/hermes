/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "hermes/VM/SharedHeap/SharedGC.h"
#include "hermes/Support/OSCompat.h"

#include <iterator>
#include <limits>
#include <new>

namespace hermes {
namespace vm {

SharedGC::SharedGC(size_t maxSize) : maxSize_(maxSize) {
  // Checked once here rather than on every region: vm_allocate_aligned asserts
  // both the size and the alignment against the OS page size, so a segment
  // smaller than a page cannot be mapped at all on a 64 KiB-page kernel. In
  // release the mapping succeeds but the kernel commits a whole page per
  // segment, which would make footprint() understate real usage several-fold.
  assert(
      kSegmentSize % oscompat::page_size() == 0 &&
      "kSegmentSize must be a multiple of OS pages, or vm_allocate_aligned "
      "cannot honour the request");
}

SharedGC::~SharedGC() {
  auto releaseAll = [this](SegmentList &list) {
    while (!list.empty()) {
      SegmentHeader &hdr = list.front();
      list.pop_front();
      releaseRegion(segmentOf(&hdr));
    }
  };
  for (auto &pg : segments_)
    releaseAll(pg.all);
  releaseAll(largeRegions_);
}

SharedGC::Segment *SharedGC::createRegion(
    uint32_t numSegments,
    uint32_t stride,
    uint32_t numCells) {
  assert(numCells >= 1 && "a region must hold at least one cell");
  assert(numCells <= kAllocBits && "a region cannot outgrow its alloc bitmap");
  // markWords covers one segment, so a region may only place cells within it.
  // Bucketed regions are one segment; an oversized region is larger but holds
  // exactly one cell. Anything else would index past markWords into allocBits.
  assert(
      firstGranule() + size_t{numCells - 1} * (stride >> LogHeapAlign) <
          kMarkBits &&
      "the last cell's granule falls outside the mark bitmap");

  const uint64_t bytes64 = (uint64_t)numSegments * kSegmentSize;
  if (LLVM_UNLIKELY(bytes64 > maxSize_))
    return nullptr;
  const size_t bytes = static_cast<size_t>(bytes64);

  size_t cur = footprint_.load(std::memory_order_relaxed);
  do {
    if (LLVM_UNLIKELY(bytes > maxSize_ - cur))
      return nullptr;
  } while (!footprint_.compare_exchange_weak(
      cur, cur + bytes, std::memory_order_relaxed, std::memory_order_relaxed));

  auto res = oscompat::vm_allocate_aligned(bytes, kSegmentSize);
  if (LLVM_UNLIKELY(!res)) {
    // Restore the footprint.
    footprint_.fetch_sub(bytes, std::memory_order_relaxed);
    return nullptr;
  }
  oscompat::vm_name(*res, bytes, "hermes-shared");

  // C++17 default construction alone does not initialize an atomic.
  // BitArray initializes the allocation bitmap in its constructor.
  auto *seg = new (*res) Segment;
  SegmentHeader *hdr = &seg->header;
  for (auto &word : hdr->markWords)
    std::atomic_init(&word, uint8_t{0});
  hdr->numSegments = numSegments;
  hdr->stride = stride;
  hdr->numCells = numCells;
  // Only worth doing where a slot may sit unclaimed: it catches an overflow
  // out of one cell into a neighbour that has never been handed out. An
  // oversized region is one cell that finishAlloc unpoisons immediately, so
  // poisoning it here is unnecessary.
  if (numCells > 1) {
    __asan_poison_memory_region(seg->allocRegion, bytes - kPayloadOffset);
  }
  return seg;
}

void SharedGC::releaseRegion(Segment *seg) {
  const size_t bytes = size_t{seg->header.numSegments} * kSegmentSize;
  seg->~Segment();
  __asan_unpoison_memory_region(seg, bytes);
  oscompat::vm_free_aligned(seg, bytes);
  footprint_.fetch_sub(bytes, std::memory_order_relaxed);
}

void *SharedGC::finishAlloc(SegmentHeader *hdr, uint32_t i) {
  void *mem = segmentOf(hdr)->allocRegion + size_t{i} * hdr->stride;
  __asan_unpoison_memory_region(mem, hdr->stride);

  // Nothing is constructed here.
  hdr->allocBits.set(i, true);
  ++hdr->liveCells;
  hdr->nextFreeHint = i + 1;

  // Mark even between close and sweep.
  setCellMarkBit(static_cast<SharedGCCell *>(mem));
  return mem;
}

void *SharedGC::allocSmallLocked(uint32_t cellSize) {
  const uint32_t bucket = SizeBuckets::indexOf(cellSize);
  Segments &pg = segments_[bucket];

  // Step over segments that filled earlier this cycle, and over the one the
  // sweeper owns. Nothing frees between sweeps, so a segment passed here
  // cannot have become allocatable again. beingSwept is tested first: the
  // sweeper is rewriting that segment's liveCells without mtx_.
  auto skipUnusable = [&pg] {
    while (
        pg.cursor != pg.all.end() &&
        (pg.cursor->beingSwept || pg.cursor->liveCells == pg.cursor->numCells))
      ++pg.cursor;
  };
  skipUnusable();
  // A sweep of this list rewinds the cursor only once it is done, so meanwhile
  // the segments it has freed slots in can be behind the cursor. At the budget,
  // mapping another segment instead would be refused.
  if (LLVM_UNLIKELY(pg.cursor == pg.all.end() && listBeingSwept_ == &pg.all)) {
    pg.cursor = pg.all.begin();
    skipUnusable();
  }

  if (LLVM_UNLIKELY(pg.cursor == pg.all.end())) {
    const uint32_t stride = SizeBuckets::strideOf(bucket);
    Segment *fresh = createRegion(
        1,
        stride,
        static_cast<uint32_t>((kSegmentSize - kPayloadOffset) / stride));
    if (LLVM_UNLIKELY(!fresh))
      return nullptr;
    pg.cursor = pg.all.insert(pg.all.end(), fresh->header);
  }

  // Every slot below the hint is occupied -- nothing frees between sweeps --
  // and every bit at or above numCells is clear, so the search stops at
  // numCells when the segment is full, which the cursor loop above has ruled
  // out.
  SegmentHeader &hdr = *pg.cursor;
  const uint32_t i = static_cast<uint32_t>(
      hdr.allocBits.findNextZeroBitFrom(hdr.nextFreeHint));
  assert(i < hdr.numCells && "the cursor segment must have a free slot");
  return finishAlloc(&hdr, i);
}

void *SharedGC::allocLargeLocked(uint32_t cellSize) {
  // Using uint64_t, otherwise it would overflow on a 32-bit platform.
  const uint64_t bytes = uint64_t{kPayloadOffset} + cellSize;
  const uint32_t numSegments =
      static_cast<uint32_t>((bytes + kSegmentSize - 1) / kSegmentSize);
  // The whole payload is charged to the one cell, as JumboHeapSegment does.
  const uint64_t stride = uint64_t{numSegments} * kSegmentSize - kPayloadOffset;
  assert(
      stride <= std::numeric_limits<uint32_t>::max() &&
      "stride exceeds the width of SegmentHeader::stride");

  Segment *seg =
      createRegion(numSegments, static_cast<uint32_t>(stride), /*numCells*/ 1);
  if (LLVM_UNLIKELY(!seg))
    return nullptr;

  void *mem = finishAlloc(&seg->header, 0);
  largeRegions_.push_back(seg->header);
  return mem;
}

void *SharedGC::allocLocked(uint32_t cellSize) {
  assert(
      isSizeHeapAligned(cellSize) && "callers must round up before allocating");
  assert(cellSize >= sizeof(SharedGCCell) && "a cell must hold its own header");
  assert(cellSize <= maxCellSize() && "a cell must not exceed maxCellSize()");

  return cellSize <= SizeBuckets::kMaxBucketSize ? allocSmallLocked(cellSize)
                                                 : allocLargeLocked(cellSize);
}

} // namespace vm
} // namespace hermes
