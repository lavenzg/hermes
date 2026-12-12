/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "hermes/VM/SharedHeap/SharedArray.h"
#include "hermes/VM/SharedHeap/SharedSlot.h"

namespace hermes {
namespace vm {

PseudoHandle<BoxedSharedObject> SharedArray::getElement(
    Runtime &runtime,
    Handle<BoxedSharedObject> owner,
    uint32_t index) {
  return SharedSlot::load<SharedArray>(runtime, owner, index);
}

bool SharedArray::setElement(
    Runtime &runtime,
    Handle<BoxedSharedObject> owner,
    uint32_t index,
    Handle<BoxedSharedObject> target) {
  return SharedSlot::store<SharedArray>(runtime, owner, index, target);
}

bool SharedArray::clearElement(
    Runtime &runtime,
    Handle<BoxedSharedObject> owner,
    uint32_t index) {
  return SharedSlot::clear<SharedArray>(runtime, owner, index);
}

} // namespace vm
} // namespace hermes
