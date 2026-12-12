/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include "hermes/VM/BoxedSharedObject.h"
#include "hermes/VM/SharedHeap/SharedGC.h"

namespace hermes {
namespace vm {

struct SharedHeapTestAccess {
  // Simulate a transfer whose sender holds the target through registration.
  static void
  bind(Runtime &runtime, SharedGCCell *cell, Handle<BoxedSharedObject> box) {
    std::lock_guard<std::mutex> lock(runtime.sharedGC_->mtx_);
    runtime.registerSharedBoxLocked(cell, box);
  }
};

} // namespace vm
} // namespace hermes
