/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include "hermes/VM/JSObject.h"
#include "hermes/VM/SharedHeap/SharedGCCell.h"

namespace hermes {
namespace vm {

/// One runtime's handle on one cell in the shared heap.
///
/// **Opaque, not transparent.** Unlike BoxedDouble there is no automatic
/// unboxing; the interpreter treats a box as an ordinary value, and will check
/// for this special kind in slow path to handle shared heap access.
class BoxedSharedObject final : public JSObject {
  friend void BoxedSharedObjectBuildMeta(const GCCell *, Metadata::Builder &);

 public:
  static const ObjectVTable vt;

  static constexpr CellKind getCellKind() {
    return CellKind::BoxedSharedObjectKind;
  }
  static bool classof(const GCCell *cell) {
    return cell->getKind() == CellKind::BoxedSharedObjectKind;
  }

#ifndef UNIT_TEST
 private:
  friend class SharedGC;
#endif
  /// Create an unbound local wrapper.
  /// The parent is null, and a box is not extensible, so it stays null. That
  /// is what the shared struct spec requires anyway, and it is also what keeps
  /// a box clear of the negative-match cache.
  static PseudoHandle<BoxedSharedObject> create(Runtime &runtime);

#ifdef UNIT_TEST
  static PseudoHandle<BoxedSharedObject> create(
      Runtime &runtime,
      SharedGCCell *cell) {
    auto box = create(runtime);
    box->setSharedCell(cell);
    return box;
  }
#endif

  /// \return the shared cell this box stands for, or null if it is not bound
  /// yet.
  SharedGCCell *getSharedCell() const {
    return sharedCell_;
  }

  /// Bind this box to \p cell, once.
  /// \pre sharedCell_ is nullptr. So a valid boxed object can't be overwritten
  /// to hold another shared cell.
  void setSharedCell(SharedGCCell *cell) {
    assert(cell && "cannot bind a box to nothing");
    assert(!sharedCell_ && "a box is bound once and never retargeted");
    sharedCell_ = cell;
  }

 public:
  BoxedSharedObject(Runtime &runtime, Handle<HiddenClass> clazz)
      : JSObject(runtime, nullptr, *clazz) {}

 private:
  friend class Runtime;

  /// Written once on map insertion. Only a dead box can be pruned, so
  /// a strong local handle keeps this registration valid through a store.
  /// The runtime outlives its local heap and this pointer never moves.
  const Runtime *registeredBy_{nullptr};

  /// Raw pointer to the cell in the shared heap. Local GC will not trace this.
  /// Instead, it's provided as roots to the collector of the shared heap. It
  /// can never be invalid as long as this boxed object is alive.
  SharedGCCell *sharedCell_{nullptr};
};

} // namespace vm
} // namespace hermes
