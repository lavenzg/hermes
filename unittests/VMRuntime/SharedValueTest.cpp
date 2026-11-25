/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "gtest/gtest.h"

#include "hermes/VM/SharedHeap/SharedValue.h"

using namespace hermes::vm;

TEST(SharedValueTest, AtomicSlot) {
  SharedGCCell cell;
  auto slot = SharedValue::empty();
  EXPECT_EQ(nullptr, slot.getPointerOrNull());
  slot.set(SharedValue::encodePointer(&cell));
  const auto copy = slot;
  slot.set(SharedValue::empty());
  EXPECT_EQ(&cell, copy.getPointer());
  EXPECT_TRUE(slot.isEmpty());
}
