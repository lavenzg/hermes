/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include "hermes/VM/BoxedSharedObject.h"
#include "hermes/VM/Runtime.h"
#include "hermes/VM/SharedHeap/SharedValue.h"

namespace hermes {
namespace vm {

/// Shared reference operations behind the concrete cell APIs. A caller
/// supplies a rooted owner and its kind-specific key, never a raw slot or
/// a saved pointer. Only the cell knows how to locate the slot.
class SharedSlot {
#define SHARED_CELL_KIND(name) friend class name;
#include "hermes/VM/CellKinds.def"
  friend struct SharedHeapTestAccess;

  template <class Cell, class Key>
  static SharedValue *
  resolve(Runtime &runtime, Handle<BoxedSharedObject> owner, Key key) {
    auto *cell = runtime.registeredSharedCell(owner);
    if (!cell || !Cell::classof(cell))
      return nullptr;
    return static_cast<Cell *>(cell)->slotAt(key);
  }

  template <class Cell, class Key>
  static PseudoHandle<BoxedSharedObject> load(
      Runtime &runtime,
      Handle<BoxedSharedObject> owner,
      Key key,
      const std::function<void()> *beforeReload = nullptr) {
    auto *slot = resolve<Cell>(runtime, owner, key);
    if (!slot)
      return {};
    // Local GC may move the box. Its handle keeps the non-moving owner
    // and hence this exact slot alive through the locked reload.
    return runtime.materializeSharedSlot(*slot, beforeReload);
  }

  template <class Cell, class Key>
  static bool store(
      Runtime &runtime,
      Handle<BoxedSharedObject> owner,
      Key key,
      Handle<BoxedSharedObject> target) {
    auto *slot = resolve<Cell>(runtime, owner, key);
    auto *cell = runtime.registeredSharedCell(target);
    if (!slot || !cell)
      return false;
    slot->set(SharedValue::encodePointer(cell));
    return true;
  }

  template <class Cell, class Key>
  static bool
  clear(Runtime &runtime, Handle<BoxedSharedObject> owner, Key key) {
    auto *slot = resolve<Cell>(runtime, owner, key);
    if (!slot)
      return false;
    slot->set(SharedValue::empty());
    return true;
  }
};

} // namespace vm
} // namespace hermes
