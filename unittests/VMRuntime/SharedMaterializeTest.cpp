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

using namespace hermes::vm;

namespace {

struct SharedMaterializeTest : ::testing::Test {
  std::shared_ptr<SharedGC> gc{std::make_shared<SharedGC>(1 << 20)};
  std::shared_ptr<Runtime> rt{Runtime::create(kTestRTConfig, gc)};
  GCScope scope{*rt};
  Handle<BoxedSharedObject> owner{
      rt->makeHandle(gc->makeBoxed<SharedArray>(*rt, 1))};

  void leaveOnlyEdge() {
    {
      GCScope inner{*rt};
      auto target = rt->makeHandle(gc->makeBoxed<SharedArray>(*rt, 3));
      ASSERT_TRUE(SharedArray::setElement(*rt, owner, 0, target));
    }
    rt->collect("test");
    rt->pruneSharedObjectBoxesIfNeeded();
    ASSERT_EQ(1u, rt->sharedObjectBoxCountSlow());
  }
};

TEST_F(SharedMaterializeTest, EmptyAndOutOfBounds) {
  EXPECT_FALSE(SharedArray::getElement(*rt, owner, 0));
  EXPECT_FALSE(SharedArray::getElement(*rt, owner, 1));
}

// Exercise a field key without adding a fictitious kind to the VM. An
// array must be rejected before any code for a different layout can run.
struct OtherLayout final : SharedGCCell {
  enum class Field { Child };

  static bool classof(const SharedGCCell *cell) {
    return !SharedArray::classof(cell);
  }

  SharedValue *slotAt(Field) {
    ADD_FAILURE() << "accessed an array as a different layout";
    return nullptr;
  }
};

TEST_F(SharedMaterializeTest, RejectsWrongKindBeforeResolvingAField) {
  EXPECT_FALSE(SharedHeapTestAccess::read<OtherLayout>(
      *rt, owner, OtherLayout::Field::Child, [] {
        ADD_FAILURE() << "prepared a box for an invalid owner";
      }));
}

TEST_F(SharedMaterializeTest, RejectsForeignAndUnregisteredOwners) {
  ASSERT_TRUE(SharedArray::setElement(*rt, owner, 0, owner));
  auto other = Runtime::create(kTestRTConfig, gc);
  GCScope foreignScope{*other};
  EXPECT_FALSE(SharedArray::getElement(*other, owner, 0));
  auto alias =
      rt->makeHandle(BoxedSharedObject::create(*rt, owner->getSharedCell()));
  EXPECT_FALSE(SharedArray::getElement(*rt, alias, 0));
  EXPECT_EQ(0u, other->sharedObjectBoxCountSlow());
}

TEST_F(
    SharedMaterializeTest,
    ReloadsSelectedSlotAfterAnotherRuntimeReplacesIt) {
  auto array = rt->makeHandle(gc->makeBoxed<SharedArray>(*rt, 2));
  ASSERT_TRUE(SharedArray::setElement(*rt, array, 0, array));
  auto writer = Runtime::create(kTestRTConfig, gc);
  GCScope writerScope{*writer};
  auto src = writer->makeHandle(
      BoxedSharedObject::create(*writer, array->getSharedCell()));
  SharedHeapTestAccess::bind(*writer, array->getSharedCell(), src);
  auto old = writer->makeHandle(gc->makeBoxed<SharedArray>(*writer, 0));
  auto next = writer->makeHandle(gc->makeBoxed<SharedArray>(*writer, 1));
  ASSERT_TRUE(SharedArray::setElement(*writer, src, 1, old));

  gc->beginCycle();
  auto result = rt->makeHandle(
      SharedHeapTestAccess::read<SharedArray>(*rt, array, 1u, [&] {
        rt->collect("move the local owner and unbound box");
        EXPECT_TRUE(SharedArray::setElement(*writer, src, 1, next));
      }));
  ASSERT_TRUE(*result);
  EXPECT_EQ(next->getSharedCell(), result->getSharedCell());
  EXPECT_EQ(nullptr, rt->findBoxForSharedCell(old->getSharedCell()));
  EXPECT_EQ(1u, gc->pendingCountSlow());
  auto first = rt->makeHandle(SharedArray::getElement(*rt, array, 0));
  EXPECT_EQ(*array, *first);
  gc->abortCycle();
}

TEST_F(SharedMaterializeTest, ColdReadThenCanonicalHit) {
  leaveOnlyEdge();
  gc->beginCycle();
  auto first = rt->makeHandle(SharedArray::getElement(*rt, owner, 0));
  ASSERT_TRUE(*first);
  EXPECT_EQ(1u, gc->pendingCountSlow());
  auto second = rt->makeHandle(SharedHeapTestAccess::read<SharedArray>(
      *rt, owner, 0, [] { ADD_FAILURE() << "a live hit allocated a box"; }));
  EXPECT_EQ(*first, *second);
  EXPECT_EQ(1u, gc->pendingCountSlow());
  gc->abortCycle();
}

TEST_F(SharedMaterializeTest, ReloadObservesClearAfterLocalGC) {
  leaveOnlyEdge();
  auto result = SharedHeapTestAccess::read<SharedArray>(*rt, owner, 0, [&] {
    rt->collect("move owner and wrapper");
    EXPECT_TRUE(SharedArray::clearElement(*rt, owner, 0));
  });
  EXPECT_FALSE(result);
  EXPECT_EQ(1u, rt->sharedObjectBoxCountSlow());
}

TEST_F(SharedMaterializeTest, ReloadCanFindAnotherLiveBox) {
  leaveOnlyEdge();
  auto replacement = rt->makeHandle(gc->makeBoxed<SharedArray>(*rt, 2));
  auto result = rt->makeHandle(
      SharedHeapTestAccess::read<SharedArray>(*rt, owner, 0, [&] {
        EXPECT_TRUE(SharedArray::setElement(*rt, owner, 0, replacement));
      }));
  EXPECT_EQ(*replacement, *result);
  EXPECT_EQ(2u, rt->sharedObjectBoxCountSlow());
}

} // namespace
