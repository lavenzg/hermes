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

#include "SharedHeapTestAccess.h"
#include "VMRuntimeTestHelpers.h"
#include "gtest/gtest.h"

#include <memory>
#include <thread>

using namespace hermes::vm;

namespace {

TEST(SharedCollectTest, ReclaimsAnUnreachableCycle) {
  auto group = std::make_shared<SharedGC>(1 << 20);
  auto rt = Runtime::create(kTestRTConfig, group);
  {
    struct : public Locals {
      PinnedValue<BoxedSharedObject> x;
      PinnedValue<BoxedSharedObject> y;
    } lv;
    LocalsRAII lraii{*rt, &lv};
    lv.x = group->makeBoxed<SharedArray>(*rt, 1);
    lv.y = group->makeBoxed<SharedArray>(*rt, 1);
    ASSERT_TRUE(SharedArray::setElement(*rt, lv.x, 0, lv.y));
    ASSERT_TRUE(SharedArray::setElement(*rt, lv.y, 0, lv.x));
    group->collect();
    EXPECT_EQ(2u, group->liveCellCountSlow());
  }
  rt->collect("drop boxes");
  group->collect(); // Dead weak values still have registered keys.
  EXPECT_EQ(2u, group->liveCellCountSlow());
  rt->pruneSharedObjectBoxesIfNeeded();
  EXPECT_GT(group->collect(), 0u);
  EXPECT_EQ(0u, group->footprint());
}

TEST(SharedCollectTest, RepeatsCloseToTracePendingChildren) {
  auto gc = std::make_shared<SharedGC>(1 << 20);
  auto rt = Runtime::create(kTestRTConfig, gc);
  struct : public Locals {
    PinnedValue<BoxedSharedObject> source;
    PinnedValue<BoxedSharedObject> dst;
    PinnedValue<BoxedSharedObject> y;
    PinnedValue<BoxedSharedObject> z;
  } lv;
  LocalsRAII lraii{*rt, &lv};
  lv.source = gc->makeBoxed<SharedArray>(*rt, 1);
  lv.y = gc->makeBoxed<SharedArray>(*rt, 1);
  lv.z = gc->makeBoxed<SharedArray>(*rt, 1);
  ASSERT_TRUE(SharedArray::setElement(*rt, lv.source, 0, lv.y));
  ASSERT_TRUE(SharedArray::setElement(*rt, lv.y, 0, lv.z));
  ASSERT_TRUE(SharedArray::setElement(*rt, lv.z, 0, lv.y));
  lv.y = nullptr;
  lv.z = nullptr;
  rt->collect("drop targets");
  rt->pruneSharedObjectBoxesIfNeeded();
  ASSERT_EQ(1u, rt->sharedObjectBoxCountSlow());
  gc->beginCycle();
  lv.dst = gc->makeBoxed<SharedArray>(*rt, 1);
  lv.y = SharedArray::getElement(*rt, lv.source, 0);
  ASSERT_TRUE(SharedArray::clearElement(*rt, lv.source, 0));
  ASSERT_TRUE(SharedArray::setElement(*rt, lv.dst, 0, lv.y));
  lv.y = nullptr;
  rt->collect("drop acquired root");
  rt->pruneSharedObjectBoxesIfNeeded();
  EXPECT_EQ(2u, rt->sharedObjectBoxCountSlow());
  EXPECT_EQ(1u, gc->drainMarkWorklist()); // Only the now-empty source.
  EXPECT_FALSE(gc->tryClose());
  EXPECT_EQ(2u, gc->drainMarkWorklist()); // Y and Z.
  EXPECT_TRUE(gc->tryClose());
  gc->sweep();
  ASSERT_EQ(4u, gc->liveCellCountSlow());
  gc->collect();
  EXPECT_EQ(4u, gc->liveCellCountSlow());
  EXPECT_TRUE(SharedArray::clearElement(*rt, lv.dst, 0));
  gc->collect();
  EXPECT_EQ(2u, gc->liveCellCountSlow());
}

TEST(SharedCollectTest, BirthAfterCloseSurvivesAndAbortRecovers) {
  auto gc = std::make_shared<SharedGC>(1 << 20);
  auto rt = Runtime::create(kTestRTConfig, gc);
  struct : public Locals {
    PinnedValue<BoxedSharedObject> owner;
  } lv;
  LocalsRAII lraii{*rt, &lv};
  gc->beginCycle();
  ASSERT_TRUE(gc->tryClose());
  lv.owner = gc->makeBoxed<SharedArray>(*rt, 0);
  gc->sweep();
  EXPECT_EQ(1u, gc->liveCellCountSlow());
  gc->beginCycle();
  gc->abortCycle();
  gc->collect();
  EXPECT_EQ(1u, gc->liveCellCountSlow());
  EXPECT_TRUE(SharedArray::classof(lv.owner->getSharedCell()));
}

TEST(SharedCollectTest, ColdMissCanSpanAnEntireCollection) {
  auto gc = std::make_shared<SharedGC>(1 << 20);
  auto rt = Runtime::create(kTestRTConfig, gc);
  struct : public Locals {
    PinnedValue<BoxedSharedObject> owner;
    PinnedValue<BoxedSharedObject> value;
  } lv;
  LocalsRAII lraii{*rt, &lv};
  lv.owner = gc->makeBoxed<SharedArray>(*rt, 1);
  lv.value = gc->makeBoxed<SharedArray>(*rt, 1);
  ASSERT_TRUE(SharedArray::setElement(*rt, lv.owner, 0, lv.value));
  lv.value = nullptr;
  rt->collect("drop target");
  auto result = SharedHeapTestAccess::read<SharedArray>(*rt, lv.owner, 0, [&] {
    ASSERT_TRUE(SharedArray::clearElement(*rt, lv.owner, 0));
    gc->collect();
    EXPECT_EQ(1u, gc->liveCellCountSlow());
  });
  EXPECT_FALSE(result);
  EXPECT_EQ(1u, rt->sharedObjectBoxCountSlow());
}

TEST(SharedCollectTest, ReacquisitionIsDeduplicatedAndDoesNotDelayClose) {
  auto gc = std::make_shared<SharedGC>(1 << 20);
  auto rt = Runtime::create(kTestRTConfig, gc);
  struct : public Locals {
    PinnedValue<BoxedSharedObject> owner;
    PinnedValue<BoxedSharedObject> value;
  } lv;
  LocalsRAII lraii{*rt, &lv};
  lv.owner = gc->makeBoxed<SharedArray>(*rt, 1);
  lv.value = gc->makeBoxed<SharedArray>(*rt, 0);
  ASSERT_TRUE(SharedArray::setElement(*rt, lv.owner, 0, lv.value));
  lv.value = nullptr;
  rt->collect("prune target");
  rt->pruneSharedObjectBoxesIfNeeded();
  gc->beginCycle();
  for (int i = 0; i < 3; ++i) {
    EXPECT_TRUE(SharedArray::getElement(*rt, lv.owner, 0));
    rt->collect("drop temporary box");
    rt->pruneSharedObjectBoxesIfNeeded();
    EXPECT_EQ(1u, gc->pendingCountSlow());
  }
  EXPECT_EQ(2u, gc->drainMarkWorklist());
  EXPECT_TRUE(gc->tryClose());
  gc->sweep();
  EXPECT_EQ(2u, gc->liveCellCountSlow());
}

TEST(SharedCollectTest, ExplicitCollectorsSerialize) {
  SharedGC gc{1 << 20};
  ASSERT_NE(nullptr, SharedArray::create(gc, 2));
  auto collect = [&] {
    for (unsigned i = 0; i < 20; ++i)
      gc.collect();
  };
  std::thread other(collect);
  collect();
  other.join();
  EXPECT_EQ(0u, gc.footprint());
}

} // namespace
