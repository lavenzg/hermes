/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include "hermes/VM/SharedHeap/SharedGC.h"

#include "hermes/VM/BoxedSharedObject.h"
#include "hermes/VM/Runtime.h"

namespace hermes {
namespace vm {

template <typename T, typename... Args>
PseudoHandle<BoxedSharedObject> SharedGC::makeBoxed(
    Runtime &runtime,
    Args... args) {
  static_assert(
      std::is_same_v<T, typename SharedCellType<T::getCellKind()>::type>,
      "use the concrete type registered for this shared cell kind");
  if (LLVM_UNLIKELY(!runtime.isAttachedTo(*this)))
    return {};
  const uint32_t size = T::allocationSize(args...);
  // Checked before the box is allocated, so a request that cannot be served
  // does not cost one.
  const OptValue<uint32_t> alignedSize = checkedAlignedSize<T>(size);
  if (LLVM_UNLIKELY(!alignedSize))
    return PseudoHandle<BoxedSharedObject>{};

  // Prepare the wrapper before taking the group mutex. Local GC may run.
  struct : public Locals {
    PinnedValue<BoxedSharedObject> box;
  } lv;
  LocalsRAII lraii(runtime, &lv);
  lv.box = BoxedSharedObject::create(runtime);
  // The local allocation may have cleared weak roots.
  runtime.pruneSharedObjectBoxesIfNeeded();

  std::lock_guard<std::mutex> lk(mtx_);
  T *cell = makeALocked<T>(*alignedSize, args...);
  if (LLVM_UNLIKELY(!cell))
    return PseudoHandle<BoxedSharedObject>{};

  // No local allocation or local GC inside this critical section.
  lv.box->setSharedCell(cell);
  runtime.registerSharedBoxLocked(cell, lv.box);
  return PseudoHandle<BoxedSharedObject>::create(*lv.box);
}

} // namespace vm
} // namespace hermes
