/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "hermes/VM/BoxedSharedObject.h"

#include "SharedHeapTestAccess.h"
#include "VMRuntimeTestHelpers.h"
#include "gtest/gtest.h"

using namespace hermes::vm;

namespace {

struct SharedObjectBoxMapTest : ::testing::Test {
  std::shared_ptr<SharedGC> group{std::make_shared<SharedGC>(1 << 20)};
  std::shared_ptr<Runtime> rt{Runtime::create(kTestRTConfig, group)};
  Runtime &runtime{*rt};
};

/// Fabricated addresses. The map only ever compares and hashes its keys, so a
/// real shared allocation would add a dependency without adding coverage.
static SharedGCCell *fakeCell(uintptr_t n) {
  return reinterpret_cast<SharedGCCell *>(n);
}

TEST_F(SharedObjectBoxMapTest, Find_OnAnUnknownCellIsNull) {
  EXPECT_EQ(nullptr, runtime.findBoxForSharedCell(fakeCell(0x1000)));
}

TEST_F(SharedObjectBoxMapTest, Find_ReturnsTheBoxThatWasRegistered) {
  // The deduplication invariant: one cell, one box, so `===` on a shared object
  // is true of itself.
  struct : public Locals {
    PinnedValue<BoxedSharedObject> box;
  } lv;
  LocalsRAII lraii{runtime, &lv};
  auto *cell = fakeCell(0x1000);
  lv.box = BoxedSharedObject::create(runtime, cell);
  SharedHeapTestAccess::bind(runtime, cell, lv.box);

  EXPECT_EQ(lv.box.get(), runtime.findBoxForSharedCell(cell));
  // And a different cell is still unknown.
  EXPECT_EQ(nullptr, runtime.findBoxForSharedCell(fakeCell(0x2000)));
}

TEST_F(SharedObjectBoxMapTest, Entries_AreVisitedOnEveryWeakRootPass) {
  // The map's WeakRoots are known to the collector through one loop in
  // markWeakRoots and nowhere else, so an entry it skips keeps a pointer the
  // collector never had the chance to update. A young-gen collection moves the
  // box, so the map must come back pointing at where it moved to.
  struct : public Locals {
    PinnedValue<BoxedSharedObject> box;
  } lv;
  LocalsRAII lraii{runtime, &lv};
  auto *cell = fakeCell(0x3000);
  lv.box = BoxedSharedObject::create(runtime, cell);
  SharedHeapTestAccess::bind(runtime, cell, lv.box);
  ASSERT_EQ(lv.box.get(), runtime.findBoxForSharedCell(cell));

  runtime.collect("test");

  // The map should agree with the pinned value after the box moves.
  EXPECT_EQ(lv.box.get(), runtime.findBoxForSharedCell(cell));
  EXPECT_EQ(cell, lv.box->getSharedCell());
}

TEST_F(SharedObjectBoxMapTest, Find_IsNullOnceTheBoxIsCollected) {
  auto *cell = fakeCell(0x4000);
  {
    struct : public Locals {
      PinnedValue<BoxedSharedObject> box;
    } lv;
    LocalsRAII lraii{runtime, &lv};
    lv.box = BoxedSharedObject::create(runtime, cell);
    SharedHeapTestAccess::bind(runtime, cell, lv.box);
    ASSERT_NE(nullptr, runtime.findBoxForSharedCell(cell));
  }
  // Nothing holds the box now.
  runtime.collect("test");

  EXPECT_EQ(nullptr, runtime.findBoxForSharedCell(cell))
      << "the map kept a dead box alive, or handed one out";
}

TEST_F(SharedObjectBoxMapTest, DeadEntries_ArePrunedOnTheNextAccess) {
  // Mark now, erase later: the weak-root pass only nulls, and the sweep happens
  // here. Erasing inside the pass is not an option -- it also runs from
  // checkWellFormed with a read-only acceptor, on by default in Debug.
  auto *dead = fakeCell(0x5000);
  auto *live = fakeCell(0x6000);

  struct : public Locals {
    PinnedValue<BoxedSharedObject> keep;
    PinnedValue<BoxedSharedObject> doomed;
  } lv;
  LocalsRAII lraii{runtime, &lv};
  lv.keep = BoxedSharedObject::create(runtime, live);
  SharedHeapTestAccess::bind(runtime, live, lv.keep);
  lv.doomed = BoxedSharedObject::create(runtime, dead);
  SharedHeapTestAccess::bind(runtime, dead, lv.doomed);
  lv.doomed = nullptr;
  ASSERT_EQ(2u, runtime.sharedObjectBoxCountSlow());

  runtime.collect("test");
  // The pass nulls but does not erase, so the entry is still there.
  ASSERT_EQ(2u, runtime.sharedObjectBoxCountSlow());

  // Any access sweeps it, and leaves the live one alone.
  EXPECT_EQ(nullptr, runtime.findBoxForSharedCell(dead));
  EXPECT_EQ(1u, runtime.sharedObjectBoxCountSlow());
  EXPECT_EQ(lv.keep.get(), runtime.findBoxForSharedCell(live));
}

TEST_F(SharedObjectBoxMapTest, Insert_DoesNotPrune) {
  // A registration under the group lock must never recursively prune.
  auto *dead = fakeCell(0x8000);
  auto *fresh = fakeCell(0x9000);

  struct : public Locals {
    PinnedValue<BoxedSharedObject> keep;
    PinnedValue<BoxedSharedObject> doomed;
  } lv;
  LocalsRAII lraii{runtime, &lv};
  lv.doomed = BoxedSharedObject::create(runtime, dead);
  SharedHeapTestAccess::bind(runtime, dead, lv.doomed);
  lv.doomed = nullptr;
  runtime.collect("test");
  ASSERT_EQ(1u, runtime.sharedObjectBoxCountSlow());

  lv.keep = BoxedSharedObject::create(runtime, fresh);
  SharedHeapTestAccess::bind(runtime, fresh, lv.keep);

  EXPECT_EQ(2u, runtime.sharedObjectBoxCountSlow())
      << "the insert pruned; that side effect belongs to lookup alone";
}

TEST_F(SharedObjectBoxMapTest, Rebinding_AfterACollectionIsAllowed) {
  // A cell whose box died can be boxed again -- the cell is still perfectly
  // alive, this runtime just stopped naming it for a while.
  auto *cell = fakeCell(0x7000);
  struct : public Locals {
    PinnedValue<BoxedSharedObject> box;
  } lv;
  LocalsRAII lraii{runtime, &lv};
  lv.box = BoxedSharedObject::create(runtime, cell);
  SharedHeapTestAccess::bind(runtime, cell, lv.box);
  lv.box = nullptr;
  runtime.collect("test");
  ASSERT_EQ(nullptr, runtime.findBoxForSharedCell(cell));

  lv.box = BoxedSharedObject::create(runtime, cell);
  SharedHeapTestAccess::bind(runtime, cell, lv.box);
  EXPECT_EQ(lv.box.get(), runtime.findBoxForSharedCell(cell));
}

} // namespace
