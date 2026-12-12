/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

namespace hermes {
namespace vm {

/// Call only with the group mutex held. Keeping the phase transitions
/// independent of storage lets the bounded checker use the same decisions.
template <class Pending>
class SharedRootBarrier {
 public:
  template <class Seed>
  void begin(Seed seed) {
    pending_.clear();
    seed();
    marking_ = true;
  }

  template <class Cell>
  void acquired(Cell cell) {
    if (marking_)
      pending_.insert(cell);
  }

  /// Drain and close in the same critical section as acquired(). Every
  /// unsuccessful attempt must have discovered at least one white cell.
  template <class Accept, class Empty>
  bool tryClose(Accept accept, Empty empty) {
    for (auto cell : pending_)
      accept(cell);
    pending_.clear();
    if (!empty())
      return false;
    marking_ = false;
    return true;
  }

  void abort() {
    pending_.clear();
    marking_ = false;
  }

  bool marking() const {
    return marking_;
  }

  const Pending &pending() const {
    return pending_;
  }

 private:
  Pending pending_;
  bool marking_{false};
};

} // namespace vm
} // namespace hermes
