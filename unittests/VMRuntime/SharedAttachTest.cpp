/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "gtest/gtest.h"

#include "hermes/VM/BoxedSharedObject.h"
#include "hermes/VM/JSArray.h"
#include "hermes/VM/SharedHeap/SharedArray.h"
#include "hermes/VM/SharedHeap/SharedGC.h"

#include "VMRuntimeTestHelpers.h"

#include <cstdint>
#include <memory>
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

} // namespace
