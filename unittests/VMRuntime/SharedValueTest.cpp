/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "gtest/gtest.h"

#include "hermes/VM/SharedHeap/SharedArray.h"
#include "hermes/VM/SharedHeap/SharedGC-inline.h"
#include "hermes/VM/SharedHeap/SharedValue.h"

#include "VMRuntimeTestHelpers.h"

#include <chrono>
#include <cstdint>
#include <thread>

TEST(SharedSlotTest, AtomicSlot) {
  using namespace hermes::vm;
  SharedGCCell cell;
  auto slot = SharedValue::empty();
  EXPECT_EQ(nullptr, slot.getPointerOrNull());
  slot.set(SharedValue::encodePointer(&cell));
  const auto copy = slot;
  slot.set(SharedValue::empty());
  EXPECT_EQ(&cell, copy.getPointer());
  EXPECT_TRUE(slot.isEmpty());
}

namespace {

using namespace hermes;
using namespace hermes::vm;

/// Ample enough that budget exhaustion is never the thing under test.
constexpr size_t kAmpleBudget = 8 << 20;

/// The length of the array the writer builds. Not 0 or 1, so a length read
/// from memory the build never wrote is unlikely to match it.
constexpr uint32_t kBuiltLength = 3;

/// What a reader saw of the cell it reached through the slot.
struct Seen {
  CellKind kind = CellKind::UninitializedKind;
  uint32_t length = 0;

  void read(SharedGCCell *cell) {
    kind = cell->getKind();
    length = static_cast<SharedArray *>(cell)->length();
  }
};

/// Hands each cell straight to a Seen. The collector's own acceptor reads only
/// the cell's mark bit, which needs the same acquire -- a cell built after its
/// slot was traced must be seen marked -- but the bit is atomic, so a stale
/// read of it is no data race. Reading the plain kind and length instead is
/// what lets ThreadSanitizer see a missing acquire.
struct ReadingAcceptor {
  Seen &seen;
  bool found = false;

  void accept(SharedGCCell *cell) {
    seen.read(cell);
    found = true;
  }
};

/// Each test publishes one newly built array from a writer thread to a reader
/// through a slot, and nothing else orders the two: no lock they share, no
/// other atomic, and no gtest macro inside either thread, since a failing one
/// takes a lock. SharedArray::create writes the array's kind and length with
/// plain stores, so the reader's reads of them are ordered after the build
/// only by the slot store's release and the read's acquire. Weaken either to
/// relaxed and ThreadSanitizer flags a data race on those fields; no other
/// build can see the difference.
struct SharedValueTest : public RuntimeTestFixture {
  SharedGC gc{kAmpleBudget};

  /// Build an array of kBuiltLength on a writer thread and store it into
  /// \p slot of \p holder, while \p read runs on a reader thread, until both
  /// are done.
  template <typename Read>
  void publish(SharedArray *holder, uint32_t slot, Read read) {
    bool observed = false;
    bool allocated = false;
    std::thread reader([&] {
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(10);
      do {
        if (read()) {
          observed = true;
          return;
        }
        std::this_thread::yield();
      } while (std::chrono::steady_clock::now() < deadline);
    });
    std::thread writer([&] {
      if (auto *built = SharedArray::create(gc, kBuiltLength)) {
        allocated = true;
        holder->set(slot, SharedValue::encodePointer(built));
      }
    });
    writer.join();
    reader.join();
    ASSERT_TRUE(allocated);
    EXPECT_TRUE(observed) << "publication timed out";
  }
};

TEST_F(SharedValueTest, Concurrent_ACopySeesTheCellAsBuilt) {
  // The route a runtime takes: SharedArray::at copies the slot, and the copy
  // constructor's load is the acquire.
  auto *holder = SharedArray::create(gc, 1);
  ASSERT_NE(nullptr, holder);
  Seen seen;
  publish(holder, 0, [&] {
    const SharedValue copy = holder->at(0);
    if (!copy.isPointer())
      return false;
    seen.read(copy.getPointer());
    return true;
  });

  EXPECT_EQ(CellKind::SharedArrayKind, seen.kind);
  EXPECT_EQ(kBuiltLength, seen.length);
}

TEST_F(SharedValueTest, Concurrent_GetPointerSeesTheCellAsBuilt) {
  // The slot read in place, with no copy. isPointer's load is relaxed, so
  // getPointer's load is the acquire.
  auto *holder = SharedArray::create(gc, 1);
  ASSERT_NE(nullptr, holder);
  Seen seen;
  publish(holder, 0, [&] {
    const SharedValue &slot = *holder->begin();
    if (!slot.isPointer())
      return false;
    seen.read(slot.getPointer());
    return true;
  });

  EXPECT_EQ(CellKind::SharedArrayKind, seen.kind);
  EXPECT_EQ(kBuiltLength, seen.length);
}

TEST_F(SharedValueTest, Concurrent_TheTracerSeesTheCellAsBuilt) {
  // The collector's route: markCell decodes each slot with getPointerOrNull,
  // whose load is the acquire.
  auto *holder = SharedArray::create(gc, 1);
  ASSERT_NE(nullptr, holder);
  Seen seen;
  publish(holder, 0, [&] {
    ReadingAcceptor acceptor{seen};
    SharedGC::markCell(acceptor, holder);
    return acceptor.found;
  });

  EXPECT_EQ(CellKind::SharedArrayKind, seen.kind);
  EXPECT_EQ(kBuiltLength, seen.length);
}

} // namespace
