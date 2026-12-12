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

TEST(SharedCollectTest, LateRootsSurviveBulkPruningAndAnEmptySource) {
  constexpr uint32_t count = 513;
  auto gc = std::make_shared<SharedGC>(1 << 20);
  auto rt = Runtime::create(kTestRTConfig, gc);
  struct : public Locals {
    PinnedValue<BoxedSharedObject> source;
    PinnedValue<BoxedSharedObject> target;
  } lv;
  LocalsRAII lraii{*rt, &lv};
  lv.source = gc->makeBoxed<SharedArray>(*rt, count);
  for (uint32_t i = 0; i < count; ++i) {
    lv.target = gc->makeBoxed<SharedArray>(*rt, 0);
    ASSERT_TRUE(SharedArray::setElement(*rt, lv.source, i, lv.target));
    lv.target = nullptr;
  }
  rt->collect("unbox children");
  rt->pruneSharedObjectBoxesIfNeeded();
  ASSERT_EQ(1u, rt->sharedObjectBoxCountSlow());
  gc->beginCycle();
  for (uint32_t i = 0; i < count; ++i) {
    EXPECT_TRUE(SharedArray::getElement(*rt, lv.source, i));
    EXPECT_TRUE(SharedArray::clearElement(*rt, lv.source, i));
  }
  rt->collect("drop acquired children");
  rt->pruneSharedObjectBoxesIfNeeded();
  EXPECT_EQ(1u, rt->sharedObjectBoxCountSlow());
  EXPECT_EQ(count, gc->pendingCountSlow());
  EXPECT_EQ(1u, gc->drainMarkWorklist());
  EXPECT_FALSE(gc->tryClose());
  EXPECT_EQ(count, gc->drainMarkWorklist());
  EXPECT_TRUE(gc->tryClose());
  gc->sweep();
  EXPECT_EQ(1u + count, gc->liveCellCountSlow());
  gc->collect();
  EXPECT_EQ(1u, gc->liveCellCountSlow());
}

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

#ifdef HERMES_SLOW_DEBUG
TEST(SharedCollectTest, DistinguishesFreedSlotsAndUnmappedRegions) {
  auto gc = std::make_shared<SharedGC>(1 << 20);
  auto rt = Runtime::create(kTestRTConfig, gc);
  struct : public Locals {
    PinnedValue<BoxedSharedObject> survivor;
    PinnedValue<BoxedSharedObject> staleSlot;
    PinnedValue<BoxedSharedObject> staleRegion;
  } lv;
  LocalsRAII lraii{*rt, &lv};
  lv.survivor = gc->makeBoxed<SharedArray>(*rt, 1);
  auto *slot = SharedArray::create(*gc, 1);
  auto *region = SharedArray::create(*gc, 2048);
  ASSERT_TRUE(*lv.survivor);
  ASSERT_TRUE(slot && region);
  ASSERT_EQ(2u, gc->regionCountSlow());
  gc->collect();
  ASSERT_EQ(1u, gc->regionCountSlow());
  // Only the test helper can create these invalid keys. The verifier must
  // reject each by address without reading the dead cell itself.
  lv.staleSlot = BoxedSharedObject::create(*rt, slot);
  SharedHeapTestAccess::bind(*rt, slot, lv.staleSlot);
  lv.staleRegion = BoxedSharedObject::create(*rt, region);
  SharedHeapTestAccess::bind(*rt, region, lv.staleRegion);
  EXPECT_EQ(2u, gc->countDanglingKeys());
}

TEST(SharedCollectTest, ValidationWalkIncludesChildrenOfMarkedBirths) {
  auto gc = std::make_shared<SharedGC>(1 << 20);
  auto rt = Runtime::create(kTestRTConfig, gc);
  struct : public Locals {
    PinnedValue<BoxedSharedObject> owner;
  } lv;
  LocalsRAII lraii{*rt, &lv};
  auto *child = SharedArray::create(*gc, 0);
  gc->beginCycle();
  lv.owner = gc->makeBoxed<SharedArray>(*rt, 1);
  // Bypass the production contract to ensure the verifier is independent.
  auto *array = static_cast<SharedArray *>(lv.owner->getSharedCell());
  array->set(0, SharedValue::encodePointer(child));
  EXPECT_EQ(1u, gc->countReachableUnmarked());
  ASSERT_TRUE(SharedArray::clearElement(*rt, lv.owner, 0));
  EXPECT_EQ(0u, gc->countReachableUnmarked());
  ASSERT_TRUE(gc->tryClose());
  gc->collect();
  EXPECT_EQ(0u, gc->countDanglingKeys());
}
#endif

TEST(SharedCollectTest, AReusedAddressGetsANewIdentity) {
  auto gc = std::make_shared<SharedGC>(1 << 20);
  auto rt = Runtime::create(kTestRTConfig, gc);
  struct : public Locals {
    PinnedValue<BoxedSharedObject> anchor;
    PinnedValue<BoxedSharedObject> next;
    PinnedValue<BoxedSharedObject> old;
  } lv;
  LocalsRAII lraii{*rt, &lv};
  lv.anchor = gc->makeBoxed<SharedArray>(*rt, 1);
  lv.old = gc->makeBoxed<SharedArray>(*rt, 1);
  auto *address = lv.old->getSharedCell();
  ASSERT_TRUE(SharedArray::setElement(*rt, lv.old, 0, lv.anchor));
  lv.old = nullptr;
  rt->collect("drop old box");
  rt->pruneSharedObjectBoxesIfNeeded();
  gc->collect();
  EXPECT_EQ(nullptr, rt->findBoxForSharedCell(address));
  lv.next = gc->makeBoxed<SharedArray>(*rt, 1);
  EXPECT_EQ(address, lv.next->getSharedCell());
  EXPECT_EQ(*lv.next, rt->findBoxForSharedCell(address));
  EXPECT_FALSE(SharedArray::getElement(*rt, lv.next, 0));
  gc->collect();
  EXPECT_EQ(2u, gc->liveCellCountSlow());
}

} // namespace
