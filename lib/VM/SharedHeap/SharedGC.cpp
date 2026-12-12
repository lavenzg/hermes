/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "hermes/Support/OSCompat.h"
#include "hermes/VM/Runtime.h"
#include "hermes/VM/SharedHeap/SharedGC-inline.h"

#include <iterator>
#include <limits>
#include <new>

namespace hermes {
namespace vm {

SharedGC::SharedGC(size_t maxSize)
    : SharedGC(maxSize, CollectorConfig{}, /*startCollector*/ false) {}

SharedGC::SharedGC(size_t maxSize, const CollectorConfig &collector)
    : SharedGC(maxSize, collector, /*startCollector*/ true) {}

SharedGC::SharedGC(
    size_t maxSize,
    const CollectorConfig &config,
    bool startCollector)
    : maxSize_(maxSize),
      collectorConfig_(config),
      hasCollector_(startCollector) {
  // Checked once here rather than on every region: vm_allocate_aligned asserts
  // both the size and the alignment against the OS page size, so a segment
  // smaller than a page cannot be mapped at all on a 64 KiB-page kernel. In
  // release the mapping succeeds but the kernel commits a whole page per
  // segment, which would make footprint() understate real usage several-fold.
  assert(
      kSegmentSize % oscompat::page_size() == 0 &&
      "kSegmentSize must be a multiple of OS pages, or vm_allocate_aligned "
      "cannot honour the request");
  triggerBytes_.store(nextTriggerBytes(0), std::memory_order_relaxed);
  if (hasCollector_)
    collectorThread_ = std::thread([this] { runCollector(); });
}

void SharedGC::attach(Runtime *runtime) {
  std::lock_guard<std::mutex> lock(mtx_);
  assert(
      std::find(runtimes_.begin(), runtimes_.end(), runtime) ==
      runtimes_.end());
  runtimes_.push_back(runtime);
}

void SharedGC::detach(Runtime *runtime) {
  std::lock_guard<std::mutex> lock(mtx_);
  auto it = std::find(runtimes_.begin(), runtimes_.end(), runtime);
  assert(it != runtimes_.end());
  runtimes_.erase(it);
  noteHeapChangeLocked();
}

SharedGC::~SharedGC() {
  if (hasCollector_) {
    {
      std::lock_guard<std::mutex> lk(collectorMtx_);
      stopCollector_ = true;
    }
    collectorCv_.notify_one();
    collectorThread_.join();
  }

  assert(runtimes_.empty() && "attached runtimes own the group");
  // No attached runtime remains. A fresh rootless cycle also handles
  // allocations made after the last sweep and any earlier aborted cycle.
  collect();
  assert(footprint() == 0 && "rootless collection left mapped regions");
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
    if (LLVM_UNLIKELY(bytes > maxSize_ - cur)) {
      // A cycle may free enough for the caller's next attempt. Only the first
      // refusal since a cycle began wakes the thread; the rest find it due.
      if (!starved_.exchange(true, std::memory_order_relaxed))
        wakeCollector();
      return nullptr;
    }
  } while (!footprint_.compare_exchange_weak(
      cur, cur + bytes, std::memory_order_relaxed, std::memory_order_relaxed));
  // Only the reservation that crosses the trigger wakes the thread. After a
  // cycle, the thread itself checks a footprint already past the new one.
  const size_t trigger = triggerBytes_.load(std::memory_order_relaxed);
  if (cur < trigger && cur + bytes >= trigger)
    wakeCollector();

  auto res = oscompat::vm_allocate_aligned(bytes, kSegmentSize);
  if (LLVM_UNLIKELY(!res)) {
    // Restore the footprint.
    footprint_.fetch_sub(bytes, std::memory_order_relaxed);
    if (!starved_.exchange(true, std::memory_order_relaxed))
      wakeCollector();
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

  noteHeapChangeLocked();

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

bool SharedGC::sweepRegion(SegmentHeader *hdr) {
  // beingSwept keeps allocation off this region, so the sweeper is its only
  // reader and writer and every operation below is plain.
  const size_t strideGranules = hdr->stride >> LogHeapAlign;
  uint32_t live = 0;

  // Skip to the allocated slots rather than testing every one: a segment that
  // decayed to a few survivors costs a word scan per free run instead of a
  // pass per slot. Clearing bit i below cannot disturb the walk, which resumes
  // at i + 1.
  for (uint32_t i = hdr->allocBits.findNextSetBitFrom(0); i < hdr->numCells;
       i = hdr->allocBits.findNextSetBitFrom(i + 1)) {
    const size_t g = firstGranule() + size_t{i} * strideGranules;
    std::atomic<uint8_t> &mw = hdr->markWords[g / kBitsPerWord];
    const uint8_t markMask = static_cast<uint8_t>(1u << (g % kBitsPerWord));

    // One load: beingSwept makes the sweeper the only writer, so the word
    // cannot change under it.
    const uint8_t word = mw.load(std::memory_order_relaxed);
    if (word & markMask) {
      mw.store(
          static_cast<uint8_t>(word & ~markMask), std::memory_order_relaxed);
      ++live;
    } else {
      hdr->allocBits.set(i, false);
    }
  }

  hdr->liveCells = live;
  hdr->nextFreeHint = 0;
  if (live == 0)
    return true;

#if LLVM_ADDRESS_SANITIZER_BUILD
  // Poison only reusable slots. Empty regions are unmapped immediately.
  for (uint32_t i = 0; i < hdr->numCells; ++i) {
    if (hdr->allocBits.at(i))
      continue;
    __asan_poison_memory_region(
        segmentOf(hdr)->allocRegion + size_t{i} * hdr->stride, hdr->stride);
  }
#endif
  return false;
}

size_t SharedGC::sweep() {
  if (marksArePartial_)
    return 0;
#ifndef NDEBUG
  assert(
      !sweeping_.exchange(true, std::memory_order_relaxed) &&
      "sweep() admits one caller at a time");
#endif
  size_t released = 0;

  // One segment at a time, not the whole class. The sweeper has to be a
  // segment's only writer. Flagging one segment leaves every other one
  // allocatable.
  auto sweepList = [this, &released](
                       SegmentList &list, SegmentList::iterator *cursor) {
    std::unique_lock<std::mutex> lk(mtx_);
    if (list.empty())
      return;
    listBeingSwept_ = &list;
    // The segment that is last when the walk begins. Allocation only appends,
    // so stopping here is what keeps a segment mapped mid-sweep out of this
    // pass.
    const SegmentList::iterator last = std::prev(list.end());

    // The iterators survive the unlock below: allocation only appends, which
    // invalidates nothing on an intrusive list, and the sweeper is the only
    // caller that erases.
    for (auto it = list.begin();;) {
      SegmentHeader &hdr = *it;
      // Read before the erase below, which is the one thing that can leave
      // `last` dangling, and only when the tail is what emptied.
      const bool atLast = it == last;
      hdr.beingSwept = true;
      lk.unlock();

      const bool emptied = sweepRegion(&hdr);

      lk.lock();
      hdr.beingSwept = false;
      if (!emptied) {
        ++it;
      } else {
        const bool cursorHere = cursor && *cursor == it;
        it = list.erase(it);
        // Update the cursor to be valid so that when mtx_ is unlocked below,
        // allocator can still access it correctly.
        if (cursorHere)
          *cursor = it;
        released += size_t{hdr.numSegments} * kSegmentSize;
        // Returned to the OS rather than pooled. This is the only place we can
        // shrink the heap without compaction.
        lk.unlock();
        releaseRegion(segmentOf(&hdr));
        lk.lock();
      }
      if (LLVM_UNLIKELY(sweepHook_)) {
        lk.unlock();
        (*sweepHook_)();
        lk.lock();
      }
      // Already at the last segment (before starting the sweeping), exit.
      if (atLast)
        break;
    }

    // Rewound because this sweep just falsified the cursor's premise that
    // everything behind it is full. So reset it to the beginning so that freed
    // space can be reused.
    if (cursor)
      *cursor = list.begin();
    listBeingSwept_ = nullptr;
  };

  for (uint32_t b = 0; b < SizeBuckets::kNumBuckets; ++b)
    sweepList(segments_[b].all, &segments_[b].cursor);
  sweepList(largeRegions_, nullptr);

#ifndef NDEBUG
  sweeping_.store(false, std::memory_order_relaxed);
#endif
  return released;
}

/// Only the collector claims old cells. Allocators can set neighboring
/// bits concurrently. A newborn has empty slots and starts marked.
struct SharedGC::MarkAcceptor {
  SharedGC &gc;

  void accept(SharedGCCell *cell) {
    if (SharedGC::isMarked(cell))
      return;
    SharedGC::setCellMarkBit(cell);
    gc.worklist_.push_back(cell);
  }
};

void SharedGC::beginCycle() {
  std::lock_guard<std::mutex> lock(mtx_);
  assert(!barrier_.marking() && worklist_.empty());
  marksArePartial_ = true;
  changedSinceCycle_.store(false, std::memory_order_relaxed);
  starved_.store(false, std::memory_order_relaxed);
  auto reset = [](SegmentList &list) {
    for (auto &region : list)
      for (auto &word : region.markWords)
        word.store(0, std::memory_order_relaxed);
  };
  for (auto &bucket : segments_)
    reset(bucket.all);
  reset(largeRegions_);

  // One snapshot across all runtimes. No removal log is needed because
  // prune and detach cannot pass an unscanned map during this transition.
  barrier_.begin([&] {
    MarkAcceptor acceptor{*this};
    for (const Runtime *runtime : runtimes_)
      for (const auto &entry : runtime->sharedObjectBoxes_)
        acceptor.accept(entry.first);
  });
}

bool SharedGC::tryClose() {
  assert(worklist_.empty());
  std::lock_guard<std::mutex> lock(mtx_);
  assert(barrier_.marking());
  MarkAcceptor acceptor{*this};
  if (!barrier_.tryClose(
          [&](SharedGCCell *cell) { acceptor.accept(cell); },
          [&] { return worklist_.empty(); }))
    return false;
#ifdef HERMES_SLOW_DEBUG
  // Prune and detach must not change the root set between close and the
  // independent walk. Rooted stores can still update atomic slots.
  assert(
      countReachableUnmarkedLocked() == 0 &&
      "reachable cell missed by marking");
#endif
  marksArePartial_ = false;
  return true;
}

size_t SharedGC::collect() {
  std::lock_guard<std::mutex> cycleLock(cycleMtx_);
  beginCycle();
  do {
    drainMarkWorklist();
  } while (!tryClose());
  const size_t released = sweep();
#ifdef HERMES_SLOW_DEBUG
  assert(countDanglingKeys() == 0 && "a box key was swept");
#endif
  {
    // Serialize the sample and threshold update with createRegion. Otherwise
    // a reservation between them could cross only the new threshold and
    // leave the background thread asleep after an explicit collection.
    std::lock_guard<std::mutex> lock(mtx_);
    triggerBytes_.store(
        nextTriggerBytes(footprint_.load(std::memory_order_relaxed)),
        std::memory_order_relaxed);
  }
  cycleCount_.fetch_add(1, std::memory_order_release);
  return released;
}

size_t SharedGC::nextTriggerBytes(size_t footprint) const {
  // In 64 bits, so that doubling cannot wrap on a 32-bit host, and the sum
  // saturates, so that a huge minTriggerBytes cannot wrap on a 64-bit one.
  const uint64_t left = footprint;
  const uint64_t minGrowth = collectorConfig_.minTriggerBytes;
  const uint64_t grown = std::max(
      left * 2, minGrowth > UINT64_MAX - left ? UINT64_MAX : left + minGrowth);
  const uint64_t halfway = left + (maxSize_ - left) / 2;
  const uint64_t trigger = std::min(grown, halfway);
  // A trigger the footprint already meets would keep a cycle due, and the
  // thread would collect back to back while nothing happens. That is a full
  // heap, or an empty one with a minTriggerBytes of 0.
  if (trigger <= left)
    return std::numeric_limits<size_t>::max();
  return static_cast<size_t>(trigger);
}

void SharedGC::noteHeapChangeLocked() {
  // All writers, including beginCycle, hold mtx_. Notify only when arming
  // the timer, so repeated allocations do not contend with its waiter.
  if (hasCollector_ && !changedSinceCycle_.load(std::memory_order_relaxed)) {
    changedSinceCycle_.store(true, std::memory_order_relaxed);
    wakeCollector();
  }
}

void SharedGC::wakeCollector() {
  if (!hasCollector_)
    return;
  // The lock, though it guards nothing here, is what keeps this wake from
  // falling between the thread's look at the state and its sleep.
  {
    std::lock_guard<std::mutex> lk(collectorMtx_);
  }
  collectorCv_.notify_one();
}

void SharedGC::runCollector() {
  oscompat::set_thread_name("hermes-sharedgc");
  using Clock = std::chrono::steady_clock;
  // Both clocks start with the thread: a cycle may start at once, and the
  // time-based trigger measures from here until the first cycle ends.
  const auto maxGap = CollectorConfig::boundedGap(collectorConfig_.maxGap);
  Clock::time_point lastEnd = Clock::now();
  Clock::time_point earliest = lastEnd;
  std::unique_lock<std::mutex> lk(collectorMtx_);
  for (;;) {
    if (stopCollector_)
      return;
    const Clock::time_point now = Clock::now();
    const bool changed = changedSinceCycle_.load(std::memory_order_relaxed);
    const bool due = footprint_.load(std::memory_order_relaxed) >=
            triggerBytes_.load(std::memory_order_relaxed) ||
        starved_.load(std::memory_order_relaxed) ||
        (changed && now - lastEnd >= maxGap);
    if (!due) {
      // With nothing changed since the last cycle there is no time to wake
      // at. A heap change or shutdown will wake the thread.
      if (changed)
        collectorCv_.wait_until(lk, lastEnd + maxGap);
      else
        collectorCv_.wait(lk);
      continue;
    }
    if (now < earliest) {
      // Due already, so only the destructor cuts the gap short.
      collectorCv_.wait_until(lk, earliest, [this] { return stopCollector_; });
      continue;
    }
    lk.unlock();
    const Clock::time_point start = Clock::now();
    collect();
    const Clock::time_point end = Clock::now();
    lk.lock();
    lastEnd = end;
    earliest = end + collectorConfig_.gapAfter(end - start);
  }
}

void SharedGC::abortCycle() {
  std::lock_guard<std::mutex> lock(mtx_);
  assert(barrier_.marking());
  barrier_.abort();
  worklist_.clear();
  // Only a subsequent complete cycle can authorize sweeping.
}

void SharedGC::markRoots(llvh::ArrayRef<SharedGCCell *> roots) {
  MarkAcceptor acceptor{*this};
  for (auto *root : roots)
    acceptor.accept(root);
}

#ifdef HERMES_SLOW_DEBUG
std::vector<const SharedGC::SegmentHeader *> SharedGC::regionsByAddressLocked()
    const {
  std::vector<const SegmentHeader *> regions;
  for (const auto &pg : segments_)
    for (const SegmentHeader &hdr : pg.all)
      regions.push_back(&hdr);
  for (const SegmentHeader &hdr : largeRegions_)
    regions.push_back(&hdr);
  // std::less, not <, which gives unrelated pointers no order.
  std::sort(regions.begin(), regions.end(), std::less<const SegmentHeader *>());
  return regions;
}

bool SharedGC::isAllocatedLocked(
    const std::vector<const SegmentHeader *> &regions,
    const SharedGCCell *cell) {
  // A cell starts in the first segment of its region, and a region's header
  // sits at that segment's base.
  const auto addr = reinterpret_cast<uintptr_t>(cell);
  const auto *base =
      reinterpret_cast<const SegmentHeader *>(addr & ~(kSegmentSize - 1));
  auto it = std::lower_bound(
      regions.begin(), regions.end(), base, std::less<const SegmentHeader *>());
  if (it == regions.end() || *it != base)
    return false;
  const SegmentHeader *hdr = *it;
  const uintptr_t first = reinterpret_cast<uintptr_t>(hdr) + kPayloadOffset;
  if (addr < first || (addr - first) % hdr->stride != 0)
    return false;
  const uintptr_t i = (addr - first) / hdr->stride;
  return i < hdr->numCells && hdr->allocBits.at(i);
}

size_t SharedGC::countReachableUnmarkedLocked() const {
  std::vector<SharedGCCell *> worklist;
  for (const auto *runtime : runtimes_)
    for (const auto &entry : runtime->sharedObjectBoxes_)
      worklist.push_back(entry.first);
  const std::vector<const SegmentHeader *> regions = regionsByAddressLocked();

  /// Queues every cell the visitor hands it. The walk keeps its own visited
  /// set rather than reading marks, because the mark acceptor stops at a
  /// marked cell, and a cell born during the cycle is marked and never traced.
  struct Queue {
    std::vector<SharedGCCell *> &cells;
    void accept(SharedGCCell *cell) {
      cells.push_back(cell);
    }
  } queue{worklist};

  llvh::DenseSet<const SharedGCCell *> visited;
  size_t lost = 0;
  while (!worklist.empty()) {
    SharedGCCell *cell = worklist.back();
    worklist.pop_back();
    if (!visited.insert(cell).second)
      continue;
    // Checked before anything reads the cell: one lost in an earlier cycle
    // has been freed, and its memory may be unmapped.
    if (!isAllocatedLocked(regions, cell)) {
      ++lost;
      continue;
    }
    if (!isMarked(cell))
      ++lost;
    markCell(queue, cell);
  }
  return lost;
}

size_t SharedGC::countDanglingKeys() const {
  std::lock_guard<std::mutex> lk(mtx_);
  const std::vector<const SegmentHeader *> regions = regionsByAddressLocked();
  size_t dangling = 0;
  for (const auto *runtime : runtimes_)
    for (const auto &entry : runtime->sharedObjectBoxes_)
      dangling += !isAllocatedLocked(regions, entry.first);
  return dangling;
}
#endif

size_t SharedGC::drainMarkWorklist() {
  MarkAcceptor acceptor{*this};
  size_t traced = 0;
  while (!worklist_.empty()) {
    auto *cell = worklist_.back();
    worklist_.pop_back();
    markCell(acceptor, cell);
    ++traced;
  }
  return traced;
}

} // namespace vm
} // namespace hermes
