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
  struct : public Locals {
    PinnedValue<BoxedSharedObject> owner;
  } fixture;
  LocalsRAII fixtureRAII{*rt, &fixture};

  void SetUp() override {
    fixture.owner = gc->makeBoxed<SharedArray>(*rt, 1);
    ASSERT_TRUE(*fixture.owner);
  }

  void leaveOnlyEdge() {
    {
      struct : public Locals {
        PinnedValue<BoxedSharedObject> target;
      } lv;
      LocalsRAII lraii{*rt, &lv};
      lv.target = gc->makeBoxed<SharedArray>(*rt, 3);
      ASSERT_TRUE(SharedArray::setElement(*rt, fixture.owner, 0, lv.target));
    }
    rt->collect("test");
    rt->pruneSharedObjectBoxesIfNeeded();
    ASSERT_EQ(1u, rt->sharedObjectBoxCountSlow());
  }
};

TEST_F(SharedMaterializeTest, EmptyAndOutOfBounds) {
  EXPECT_FALSE(SharedArray::getElement(*rt, fixture.owner, 0));
  EXPECT_FALSE(SharedArray::getElement(*rt, fixture.owner, 1));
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
      *rt, fixture.owner, OtherLayout::Field::Child, [] {
        ADD_FAILURE() << "prepared a box for an invalid owner";
      }));
}

TEST_F(SharedMaterializeTest, RejectsForeignAndUnregisteredOwners) {
  ASSERT_TRUE(SharedArray::setElement(*rt, fixture.owner, 0, fixture.owner));
  auto other = Runtime::create(kTestRTConfig, gc);
  EXPECT_FALSE(SharedArray::getElement(*other, fixture.owner, 0));
  struct : public Locals {
    PinnedValue<BoxedSharedObject> alias;
  } lv;
  LocalsRAII lraii{*rt, &lv};
  lv.alias = BoxedSharedObject::create(*rt, fixture.owner->getSharedCell());
  EXPECT_FALSE(SharedArray::getElement(*rt, lv.alias, 0));
  EXPECT_EQ(0u, other->sharedObjectBoxCountSlow());
}

TEST_F(
    SharedMaterializeTest,
    ReloadsSelectedSlotAfterAnotherRuntimeReplacesIt) {
  struct : public Locals {
    PinnedValue<BoxedSharedObject> array;
    PinnedValue<BoxedSharedObject> result;
    PinnedValue<BoxedSharedObject> first;
  } lv;
  LocalsRAII lraii{*rt, &lv};
  lv.array = gc->makeBoxed<SharedArray>(*rt, 2);
  ASSERT_TRUE(SharedArray::setElement(*rt, lv.array, 0, lv.array));
  auto writer = Runtime::create(kTestRTConfig, gc);
  struct : public Locals {
    PinnedValue<BoxedSharedObject> src;
    PinnedValue<BoxedSharedObject> old;
    PinnedValue<BoxedSharedObject> next;
  } writerRoots;
  LocalsRAII writerRAII{*writer, &writerRoots};
  writerRoots.src =
      BoxedSharedObject::create(*writer, lv.array->getSharedCell());
  SharedHeapTestAccess::bind(
      *writer, lv.array->getSharedCell(), writerRoots.src);
  writerRoots.old = gc->makeBoxed<SharedArray>(*writer, 0);
  writerRoots.next = gc->makeBoxed<SharedArray>(*writer, 1);
  ASSERT_TRUE(
      SharedArray::setElement(*writer, writerRoots.src, 1, writerRoots.old));

  gc->beginCycle();
  lv.result = SharedHeapTestAccess::read<SharedArray>(*rt, lv.array, 1u, [&] {
    rt->collect("move the local owner and unbound box");
    EXPECT_TRUE(
        SharedArray::setElement(*writer, writerRoots.src, 1, writerRoots.next));
  });
  ASSERT_TRUE(*lv.result);
  EXPECT_EQ(writerRoots.next->getSharedCell(), lv.result->getSharedCell());
  EXPECT_EQ(
      nullptr, rt->findBoxForSharedCell(writerRoots.old->getSharedCell()));
  EXPECT_EQ(1u, gc->pendingCountSlow());
  lv.first = SharedArray::getElement(*rt, lv.array, 0);
  EXPECT_EQ(*lv.array, *lv.first);
  gc->abortCycle();
}

TEST_F(SharedMaterializeTest, ColdReadThenCanonicalHit) {
  struct : public Locals {
    PinnedValue<BoxedSharedObject> first;
    PinnedValue<BoxedSharedObject> second;
  } lv;
  LocalsRAII lraii{*rt, &lv};
  leaveOnlyEdge();
  gc->beginCycle();
  lv.first = SharedArray::getElement(*rt, fixture.owner, 0);
  ASSERT_TRUE(*lv.first);
  EXPECT_EQ(1u, gc->pendingCountSlow());
  lv.second =
      SharedHeapTestAccess::read<SharedArray>(*rt, fixture.owner, 0, [] {
        ADD_FAILURE() << "a live hit allocated a box";
      });
  EXPECT_EQ(*lv.first, *lv.second);
  EXPECT_EQ(1u, gc->pendingCountSlow());
  gc->abortCycle();
}

TEST_F(SharedMaterializeTest, ReloadObservesClearAfterLocalGC) {
  leaveOnlyEdge();
  auto result =
      SharedHeapTestAccess::read<SharedArray>(*rt, fixture.owner, 0, [&] {
        rt->collect("move owner and wrapper");
        EXPECT_TRUE(SharedArray::clearElement(*rt, fixture.owner, 0));
      });
  EXPECT_FALSE(result);
  EXPECT_EQ(1u, rt->sharedObjectBoxCountSlow());
}

TEST_F(SharedMaterializeTest, ReloadCanFindAnotherLiveBox) {
  struct : public Locals {
    PinnedValue<BoxedSharedObject> replacement;
    PinnedValue<BoxedSharedObject> result;
  } lv;
  LocalsRAII lraii{*rt, &lv};
  leaveOnlyEdge();
  lv.replacement = gc->makeBoxed<SharedArray>(*rt, 2);
  lv.result =
      SharedHeapTestAccess::read<SharedArray>(*rt, fixture.owner, 0, [&] {
        EXPECT_TRUE(
            SharedArray::setElement(*rt, fixture.owner, 0, lv.replacement));
      });
  EXPECT_EQ(*lv.replacement, *lv.result);
  EXPECT_EQ(2u, rt->sharedObjectBoxCountSlow());
}

} // namespace
