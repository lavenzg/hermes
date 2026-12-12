/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include "hermes/VM/CellKind.h"
#include "hermes/VM/HeapAlign.h"
#include "hermes/VM/SharedHeap/SharedGC.h"
#include "hermes/VM/SharedHeap/SharedGCCell.h"
#include "hermes/VM/SharedHeap/SharedValue.h"

#include "llvh/Support/TrailingObjects.h"

#include <cassert>
#include <cstdint>
#include <limits>
#include <new>

namespace hermes {
namespace vm {

template <typename T>
class Handle;

/// A fixed-length array of shared slots.
///
/// Elements sit inline, immediately after the header, following ArrayStorage's
/// use of TrailingObjects. A SharedArray never grows -- TC39 fixes its length
/// at construction -- so there is no butterfly and nothing to reallocate: the
/// element count picks a size bucket once and the cell never changes size. That
/// is also why length_ needs no atomic; only the elements are ever written
/// after construction.
///
/// The length is stored rather than derived from the cell's extent. The only
/// size available is the owning segment's stride, which is the *rounded* size
/// class, so a 24-element array and a 27-element one can share one -- and
/// `length` is JS-observable, so it has to be exact whatever the collector
/// needs. It costs nothing: the four bytes sit in padding the alignment forces
/// anyway.
class SharedArray final
    : public SharedGCCell,
      private llvh::TrailingObjects<SharedArray, SharedValue> {
  friend llvh::TrailingObjects<SharedArray, SharedValue>;

  uint32_t length_;

 public:
  static constexpr CellKind getCellKind() {
    return CellKind::SharedArrayKind;
  }

  static bool classof(const SharedGCCell *cell) {
    return cell->getKind() == getCellKind();
  }

  /// Bytes an array of \p length elements occupies.
  /// \return UINT32_MAX, which makeBoxed and makeA refuse, if no cell can be
  ///   that big.
  static constexpr uint32_t allocationSize(uint32_t length) {
    // In 64 bits: past about 2^29 elements the size does not fit in 32, and a
    // truncated one would be a tiny cell that the constructor overruns.
    const uint64_t size =
        sizeof(SharedArray) + uint64_t{length} * sizeof(SharedValue);
    if (size > SharedGC::maxCellSize())
      return std::numeric_limits<uint32_t>::max();
    return heapAlignSize(static_cast<gcheapsize_t>(size));
  }

#ifdef UNIT_TEST
  /// Allocate an array of \p length elements in \p gc and construct it.
  /// Test-only: the array is in no runtime's box map, so nothing keeps it
  /// alive. Production code allocates one with makeBoxed, sized by
  /// allocationSize.
  ///
  /// \return nullptr if no cell can hold \p length elements or the shared
  ///   heap's budget is exhausted.
  static SharedArray *create(SharedGC &gc, uint32_t length) {
    return gc.makeA<SharedArray>(allocationSize(length), length);
  }
#endif

  uint32_t length() const {
    return length_;
  }

  /// Access an element through a local, registered box for this array.
  static PseudoHandle<BoxedSharedObject>
  getElement(Runtime &runtime, Handle<BoxedSharedObject> owner, uint32_t index);
  static bool setElement(
      Runtime &runtime,
      Handle<BoxedSharedObject> owner,
      uint32_t index,
      Handle<BoxedSharedObject> target);
  static bool clearElement(
      Runtime &runtime,
      Handle<BoxedSharedObject> owner,
      uint32_t index);

#ifdef UNIT_TEST
  SharedValue at(uint32_t i) const {
    assert(i < length_ && "index out of range");
    return data()[i];
  }

  void set(uint32_t i, SharedValue v) {
    assert(i < length_ && "index out of range");
    data()[i].set(v);
  }
#endif

  /// Elements are contiguous, so a tracer walks length() of them from here.
  const SharedValue *begin() const {
    return data();
  }
  const SharedValue *end() const {
    return data() + length_;
  }

 private:
  /// makeA placement-news this; nothing else should.
  friend class SharedGC;

  friend class SharedSlot;

  /// Select live storage only after SharedSlot checks the owner's kind.
  SharedValue *slotAt(uint32_t index) {
    return index < length_ ? &data()[index] : nullptr;
  }

  explicit SharedArray(uint32_t length) : length_(length) {
    // Start the lifetime of each atomic even when reusing a dirty slot.
    for (uint32_t i = 0; i < length; ++i)
      new (data() + i) SharedValue(SharedValue::empty());
  }

  SharedValue *data() {
    return getTrailingObjects<SharedValue>();
  }
  const SharedValue *data() const {
    return getTrailingObjects<SharedValue>();
  }
};

static_assert(
    alignof(SharedArray) <= HeapAlign,
    "SharedArray must not out-align the heap");

} // namespace vm
} // namespace hermes
