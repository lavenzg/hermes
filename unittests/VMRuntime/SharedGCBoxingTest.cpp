/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "hermes/VM/GC.h"
#include "hermes/VM/HeapAlign.h"
#include "hermes/VM/SharedHeap/SharedArray.h"
#include "hermes/VM/SharedHeap/SharedGCBoxing-inline.h"

#include "VMRuntimeTestHelpers.h"
#include "gtest/gtest.h"

#include <memory>

using namespace hermes::vm;

namespace {

/// Ample enough that budget exhaustion is never the thing under test.
constexpr size_t kAmpleBudget = 8 << 20;

struct AttachedRuntime {
  std::shared_ptr<SharedGC> heap;
  SharedGC &gc{*heap};
  std::shared_ptr<Runtime> rt{Runtime::create(kTestRTConfig, heap)};
  Runtime &runtime{*rt};

  explicit AttachedRuntime(size_t budget)
      : heap(std::make_shared<SharedGC>(budget)) {}
};

struct SharedGCBoxingTest : public ::testing::Test {
  AttachedRuntime ample{kAmpleBudget};
  SharedGC &gc{ample.gc};
  Runtime &runtime{ample.runtime};
};

TEST_F(SharedGCBoxingTest, MakesDistinctRegisteredArrays) {
  struct : public Locals {
    PinnedValue<BoxedSharedObject> first;
    PinnedValue<BoxedSharedObject> second;
  } lv;
  LocalsRAII lraii{runtime, &lv};
  lv.first = gc.makeBoxed<SharedArray>(runtime, 3);
  lv.second = gc.makeBoxed<SharedArray>(runtime, 3);
  ASSERT_TRUE(*lv.first);
  ASSERT_TRUE(*lv.second);
  auto *cell = static_cast<SharedArray *>(lv.first->getSharedCell());
  ASSERT_NE(nullptr, cell);
  EXPECT_EQ(3u, cell->length());
  EXPECT_EQ(lv.first.get(), runtime.findBoxForSharedCell(cell));
  EXPECT_NE(cell, lv.second->getSharedCell());
  EXPECT_EQ(2u, runtime.sharedObjectBoxCountSlow());
}

TEST_F(SharedGCBoxingTest, RejectsAnotherGroup) {
  SharedGC other{1 << 20};
  EXPECT_FALSE(other.makeBoxed<SharedArray>(runtime, 1));
  EXPECT_EQ(0u, other.footprint());
}

TEST_F(SharedGCBoxingTest, MakeBoxed_RejectsAnOversizedRequest) {
  // Past what any region can hold, so the request is rejected before the box is
  // even allocated. allocLocked only asserts this, so letting it through is a
  // Release-build corruption rather than a clean failure.
  //
  // The empty box map at the end of this test cannot show that the rejection
  // came *before* the box: the budget-exhausted path leaves the map empty too,
  // and that one does allocate a box first. Watching the local heap is what
  // separates them, so it is what actually pins the ordering the header
  // advertises.
  //
  // totalAllocatedBytes rather than DebugHeapInfo::numAllocatedObjects: the
  // latter is only maintained by MallocGC, so under the default Hades build it
  // sits at zero and would make this assertion vacuous. This one is cumulative,
  // so a young-gen collection landing in the middle cannot lower it either.
  GCBase::HeapInfo heapInfo;
  runtime.getHeap().getHeapInfo(heapInfo);
  const uint64_t allocatedBefore = heapInfo.totalAllocatedBytes;

  EXPECT_FALSE(gc.makeBoxed<SharedArray>(runtime, SharedGC::maxCellSize()));

  runtime.getHeap().getHeapInfo(heapInfo);
  EXPECT_EQ(allocatedBefore, heapInfo.totalAllocatedBytes)
      << "the size check ran after the box was allocated";

  // And a size whose rounding overflows 32 bits must not wrap into a small one
  // and quietly allocate a cell far too short for its caller.
  EXPECT_FALSE(gc.makeBoxed<SharedArray>(runtime, UINT32_MAX));

  EXPECT_EQ(0u, runtime.sharedObjectBoxCountSlow())
      << "a rejected request left an entry behind";
}

TEST_F(SharedGCBoxingTest, MakeBoxed_IsEmptyWhenTheBudgetIsExhausted) {
  // The other failure path: the request is servable in principle, so the box is
  // allocated, and only then does the cell allocation fail. The box is dropped
  // on the floor as garbage and nothing is published.
  AttachedRuntime small{SharedGC::kSegmentSize};

  struct : public Locals {
    PinnedValue<BoxedSharedObject> first;
  } lv;
  LocalsRAII lraii{small.runtime, &lv};
  lv.first = small.gc.makeBoxed<SharedArray>(small.runtime, 1u);
  EXPECT_TRUE(*lv.first);
  EXPECT_EQ(1u, small.runtime.sharedObjectBoxCountSlow());

  // A second size bucket would need a second segment, which the budget refuses.
  EXPECT_FALSE(small.gc.makeBoxed<SharedArray>(small.runtime, 1024u));
  EXPECT_EQ(1u, small.runtime.sharedObjectBoxCountSlow())
      << "a failed allocation published something";
}

TEST_F(SharedGCBoxingTest, MakeBoxed_RestoresCallerLocalsOnFailure) {
  // A failed allocation creates a temporary box on each retry. Each call
  // must pop its own locals and leave the caller's root intact.
  AttachedRuntime small{SharedGC::kSegmentSize};
  struct : public Locals {
    PinnedValue<BoxedSharedObject> first;
  } lv;
  LocalsRAII lraii{small.runtime, &lv};
  lv.first = small.gc.makeBoxed<SharedArray>(small.runtime, 1u);
  ASSERT_TRUE(*lv.first);
  auto *cell = lv.first->getSharedCell();

  for (int i = 0; i < 16; ++i) {
    EXPECT_FALSE(small.gc.makeBoxed<SharedArray>(small.runtime, 1024u));
    ASSERT_EQ(&lv, small.runtime.vmLocals);
  }
  small.runtime.collect("after failed allocations");
  EXPECT_EQ(lv.first.get(), small.runtime.findBoxForSharedCell(cell));
  EXPECT_EQ(cell, lv.first->getSharedCell());
}

TEST_F(SharedGCBoxingTest, MakeBoxed_PrunesWhatALocalGCFoundDead) {
  // A runtime that only allocates never looks anything up. If allocating did
  // not prune, every key it inserted would stay a root after its box died.
  struct : public Locals {
    PinnedValue<BoxedSharedObject> kept;
    PinnedValue<BoxedSharedObject> made;
  } lv;
  LocalsRAII lraii{runtime, &lv};
  lv.kept = gc.makeBoxed<SharedArray>(runtime, 1u);
  ASSERT_TRUE(*lv.kept);
  // Rooted by nothing, so the collection finds this box dead.
  EXPECT_TRUE(gc.makeBoxed<SharedArray>(runtime, 2u));
  runtime.collect("test");
  ASSERT_EQ(2u, runtime.sharedObjectBoxCountSlow())
      << "the collection erased an entry itself";

  lv.made = gc.makeBoxed<SharedArray>(runtime, 3u);
  ASSERT_TRUE(*lv.made);
  EXPECT_EQ(2u, runtime.sharedObjectBoxCountSlow())
      << "the dead entry outlived the allocation, or a live one did not";
}

TEST_F(SharedGCBoxingTest, MakeBoxed_SurvivesALocalGC) {
  // The box moves; the raw cell pointer it carries must not be touched, and the
  // map must follow the box to where it moved.
  struct : public Locals {
    PinnedValue<BoxedSharedObject> box;
  } lv;
  LocalsRAII lraii{runtime, &lv};
  lv.box = gc.makeBoxed<SharedArray>(runtime, 17u);
  ASSERT_TRUE(*lv.box);
  auto *cell = lv.box->getSharedCell();
  [[maybe_unused]] auto *before = lv.box.get();

  runtime.collect("test");

#if HERMESVM_GCKIND != _HERMESVM_GCVALUE_MALLOC
  // Hades evacuates the young generation, so a box allocated a moment ago
  // always moves. Without this the map check below would hold trivially.
  //
  // Hades only. MallocGC relocates a cell just under handle sanitization
  // (MallocGC.cpp's accept()); otherwise it marks in place and the box stays
  // put, so asserting movement there would fail on correct code.
  ASSERT_NE(before, lv.box.get());
#endif
  EXPECT_EQ(cell, lv.box->getSharedCell());
  EXPECT_EQ(17u, static_cast<SharedArray *>(cell)->length());
  EXPECT_EQ(lv.box.get(), runtime.findBoxForSharedCell(cell));
}

} // namespace
