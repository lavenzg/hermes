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
  struct : public Locals {
    PinnedValue<BoxedSharedObject> owner;
    PinnedValue<BoxedSharedObject> target;
    PinnedValue<BoxedSharedObject> unregistered;
    PinnedValue<BoxedSharedObject> alias;
  } aRoots;
  LocalsRAII aRAII{*a, &aRoots};
  struct : public Locals {
    PinnedValue<BoxedSharedObject> foreign;
  } bRoots;
  LocalsRAII bRAII{*b, &bRoots};
  aRoots.owner = group->makeBoxed<SharedArray>(*a, 1);
  aRoots.target = group->makeBoxed<SharedArray>(*a, 0);
  bRoots.foreign = group->makeBoxed<SharedArray>(*b, 0);
  aRoots.unregistered =
      BoxedSharedObject::create(*a, aRoots.target->getSharedCell());
  EXPECT_FALSE(
      SharedArray::setElement(*a, aRoots.owner, 0, aRoots.unregistered));
  aRoots.alias = BoxedSharedObject::create(*a, aRoots.owner->getSharedCell());
  EXPECT_FALSE(SharedArray::setElement(*a, aRoots.alias, 0, aRoots.target));
  a->collect("move both registered boxes");
  EXPECT_FALSE(SharedArray::setElement(*a, aRoots.owner, 0, bRoots.foreign));
  EXPECT_FALSE(SharedArray::setElement(*b, aRoots.owner, 0, bRoots.foreign));
  EXPECT_FALSE(SharedArray::setElement(*a, aRoots.owner, 1, aRoots.target));
  EXPECT_TRUE(SharedArray::setElement(*a, aRoots.owner, 0, aRoots.target));
  auto *array = static_cast<SharedArray *>(aRoots.owner->getSharedCell());
  EXPECT_EQ(aRoots.target->getSharedCell(), array->at(0).getPointerOrNull());
  EXPECT_FALSE(SharedArray::clearElement(*b, aRoots.owner, 0));
  EXPECT_FALSE(SharedArray::clearElement(*a, aRoots.alias, 0));
  EXPECT_FALSE(SharedArray::clearElement(*a, aRoots.owner, 1));
  EXPECT_EQ(aRoots.target->getSharedCell(), array->at(0).getPointerOrNull());
  EXPECT_TRUE(SharedArray::clearElement(*a, aRoots.owner, 0));
  EXPECT_TRUE(array->at(0).isEmpty());
}

} // namespace
