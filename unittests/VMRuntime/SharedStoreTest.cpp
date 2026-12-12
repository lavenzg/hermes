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

TEST(SharedStoreTest, RequiresLocalOwnersAndTargets) {
  auto group = std::make_shared<SharedGC>(1 << 20);
  auto a = Runtime::create(kTestRTConfig, group);
  auto b = Runtime::create(kTestRTConfig, group);
  GCScope sa(*a);
  GCScope sb(*b);
  auto owner = a->makeHandle(group->makeBoxed<SharedArray>(*a, 1));
  auto target = a->makeHandle(group->makeBoxed<SharedArray>(*a, 0));
  auto foreign = b->makeHandle(group->makeBoxed<SharedArray>(*b, 0));
  auto unregistered =
      a->makeHandle(BoxedSharedObject::create(*a, target->getSharedCell()));
  EXPECT_FALSE(SharedArray::setElement(*a, owner, 0, unregistered));
  auto alias =
      a->makeHandle(BoxedSharedObject::create(*a, owner->getSharedCell()));
  EXPECT_FALSE(SharedArray::setElement(*a, alias, 0, target));
  a->collect("move both registered boxes");
  EXPECT_FALSE(SharedArray::setElement(*a, owner, 0, foreign));
  EXPECT_FALSE(SharedArray::setElement(*b, owner, 0, foreign));
  EXPECT_FALSE(SharedArray::setElement(*a, owner, 1, target));
  EXPECT_TRUE(SharedArray::setElement(*a, owner, 0, target));
  auto *array = static_cast<SharedArray *>(owner->getSharedCell());
  EXPECT_EQ(target->getSharedCell(), array->at(0).getPointerOrNull());
  EXPECT_FALSE(SharedArray::clearElement(*b, owner, 0));
  EXPECT_FALSE(SharedArray::clearElement(*a, alias, 0));
  EXPECT_FALSE(SharedArray::clearElement(*a, owner, 1));
  EXPECT_EQ(target->getSharedCell(), array->at(0).getPointerOrNull());
  EXPECT_TRUE(SharedArray::clearElement(*a, owner, 0));
  EXPECT_TRUE(array->at(0).isEmpty());
}

} // namespace
