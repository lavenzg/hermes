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

TEST(SharedRootScanTest, SeedsAllMapsAndDefersLateKeys) {
  auto group = std::make_shared<SharedGC>(1 << 20);
  auto a = Runtime::create(kTestRTConfig, group);
  auto b = Runtime::create(kTestRTConfig, group);
  {
    GCScope sa(*a);
    GCScope sb(*b);
    auto first = a->makeHandle(group->makeBoxed<SharedArray>(*a, 0));
    auto second = b->makeHandle(group->makeBoxed<SharedArray>(*b, 1));
    auto *garbage = SharedArray::create(*group, 1);
    group->beginCycle();
    EXPECT_TRUE(SharedGC::isMarked(first->getSharedCell()));
    EXPECT_TRUE(SharedGC::isMarked(second->getSharedCell()));
    EXPECT_FALSE(SharedGC::isMarked(garbage));
    EXPECT_EQ(2u, group->drainMarkWorklist());
    EXPECT_EQ(0u, group->pendingCountSlow());
    auto late = a->makeHandle(group->makeBoxed<SharedArray>(*a, 1));
    EXPECT_TRUE(SharedGC::isMarked(late->getSharedCell()));
  }
  a.reset();
  EXPECT_EQ(1u, group->pendingCountSlow());
  group->abortCycle();
  EXPECT_EQ(0u, group->pendingCountSlow());
  group->sweep();
  EXPECT_EQ(4u, group->liveCellCountSlow());
  group->beginCycle();
  EXPECT_EQ(1u, group->drainMarkWorklist());
  group->abortCycle();
}

} // namespace
