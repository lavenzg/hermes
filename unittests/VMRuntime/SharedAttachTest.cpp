/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "gtest/gtest.h"

#include "SharedHeapTestAccess.h"
#include "hermes/VM/BoxedSharedObject.h"
#include "hermes/VM/JSArray.h"
#include "hermes/VM/SharedHeap/SharedArray.h"
#include "hermes/VM/SharedHeap/SharedGC.h"
#include "hermes/VM/SharedHeap/SharedGCBoxing-inline.h"

#include "VMRuntimeTestHelpers.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

namespace {

using namespace hermes;
using namespace hermes::vm;

constexpr size_t kAmpleBudget = 8 << 20;

struct SharedAttachTest : public ::testing::Test {
  std::shared_ptr<SharedGC> gc{std::make_shared<SharedGC>(kAmpleBudget)};

  std::shared_ptr<Runtime> attach() {
    return Runtime::create(kTestRTConfig, gc);
  }
};

TEST_F(SharedAttachTest, Attach_RegistersAndDeregisters) {
  EXPECT_EQ(0u, gc->runtimeCountSlow());
  {
    auto rt = attach();
    EXPECT_EQ(1u, gc->runtimeCountSlow());
    {
      auto rt2 = attach();
      EXPECT_EQ(2u, gc->runtimeCountSlow());
    }
    EXPECT_EQ(1u, gc->runtimeCountSlow()) << "the second did not deregister";
  }
  EXPECT_EQ(0u, gc->runtimeCountSlow());
}

TEST_F(SharedAttachTest, Attach_IsOptional) {
  // A runtime created with no shared heap must be unaffected by one existing.
  auto plain = Runtime::create(kTestRTConfig);
  EXPECT_EQ(0u, gc->runtimeCountSlow());
}

TEST_F(SharedAttachTest, Deregistration_BeatsMemberTeardown) {
  // The drop belongs in a post-shutdown deleter, not left to the member's own
  // destructor. Both deregister eventually, so only the timing tells them
  // apart: deleters run in registration order, so one registered here runs
  // after the runtime's own and can see that it already happened.
  size_t countInsideDeleter = 99;
  {
    auto rt = attach();
    rt->addPostShutdownDeleter(
        [&] { countInsideDeleter = gc->runtimeCountSlow(); });
    ASSERT_EQ(1u, gc->runtimeCountSlow());
  }
  EXPECT_EQ(0u, countInsideDeleter)
      << "deregistration did not happen in the runtime's own post-shutdown "
         "deleter";
}

TEST_F(SharedAttachTest, AttachAndDetachWhileCollecting) {
  std::atomic<bool> stop{false};
  std::thread collector([&] {
    while (!stop.load(std::memory_order_acquire)) {
      gc->collect();
      std::this_thread::yield();
    }
  });
  for (unsigned i = 0; i < 8; ++i) {
    auto rt = attach();
    struct : public Locals {
      PinnedValue<BoxedSharedObject> owner;
    } lv;
    LocalsRAII lraii{*rt, &lv};
    lv.owner = gc->makeBoxed<SharedArray>(*rt, 1);
    EXPECT_TRUE(SharedArray::setElement(*rt, lv.owner, 0, lv.owner));
    EXPECT_TRUE(SharedArray::getElement(*rt, lv.owner, 0));
  }
  stop.store(true, std::memory_order_release);
  collector.join();
  EXPECT_EQ(0u, gc->runtimeCountSlow());
  gc->collect();
  EXPECT_EQ(0u, gc->footprint());
}

TEST_F(SharedAttachTest, LastOwnerRemainsAttachedThroughShutdownCallbacks) {
  auto rt = attach();
  std::weak_ptr<SharedGC> weak = gc;
  rt->addShutdownCallback([weak, raw = rt.get()] {
    auto group = weak.lock();
    ASSERT_TRUE(group);
    EXPECT_TRUE(raw->isAttachedTo(*group));
    struct : public Locals {
      PinnedValue<BoxedSharedObject> box;
    } lv;
    LocalsRAII lraii{*raw, &lv};
    lv.box = group->makeBoxed<SharedArray>(*raw, 2);
    ASSERT_TRUE(*lv.box);
    group->collect();
    EXPECT_EQ(1u, group->liveCellCountSlow());
  });
  gc.reset();
  rt.reset();
  EXPECT_TRUE(weak.expired());
}

TEST_F(SharedAttachTest, LateReaderDetachesAfterStoringIntoScannedArray) {
  auto a = attach();
  struct : public Locals {
    PinnedValue<BoxedSharedObject> dest;
    PinnedValue<BoxedSharedObject> source;
    PinnedValue<BoxedSharedObject> child;
  } aRoots;
  LocalsRAII aRAII{*a, &aRoots};
  aRoots.dest = gc->makeBoxed<SharedArray>(*a, 1);
  aRoots.source = gc->makeBoxed<SharedArray>(*a, 1);
  aRoots.child = gc->makeBoxed<SharedArray>(*a, 0);
  ASSERT_TRUE(SharedArray::setElement(*a, aRoots.source, 0, aRoots.child));
  aRoots.child = nullptr;
  a->collect("drop child");
  a->pruneSharedObjectBoxesIfNeeded();
  // Transfer the two rooted owners before opening the cycle.
  auto b = attach();
  {
    struct : public Locals {
      PinnedValue<BoxedSharedObject> source;
      PinnedValue<BoxedSharedObject> dest;
      PinnedValue<BoxedSharedObject> target;
    } bRoots;
    LocalsRAII bRAII{*b, &bRoots};
    auto transfer = [&](Handle<BoxedSharedObject> from,
                        MutableHandle<BoxedSharedObject> to) {
      auto *cell = from->getSharedCell();
      to = BoxedSharedObject::create(*b, cell);
      SharedHeapTestAccess::bind(*b, cell, to);
    };
    transfer(aRoots.source, bRoots.source);
    transfer(aRoots.dest, bRoots.dest);
    gc->beginCycle();
    bRoots.target = SharedArray::getElement(*b, bRoots.source, 0);
    ASSERT_TRUE(SharedArray::clearElement(*b, bRoots.source, 0));
    EXPECT_EQ(2u, gc->drainMarkWorklist());
    ASSERT_TRUE(SharedArray::setElement(*b, bRoots.dest, 0, bRoots.target));
  }
  b.reset();
  EXPECT_EQ(1u, gc->pendingCountSlow());
  EXPECT_FALSE(gc->tryClose());
  EXPECT_EQ(1u, gc->drainMarkWorklist());
  EXPECT_TRUE(gc->tryClose());
  gc->sweep();
  ASSERT_EQ(3u, gc->liveCellCountSlow());
  gc->collect();
  EXPECT_TRUE(SharedArray::getElement(*a, aRoots.dest, 0));
}

} // namespace
