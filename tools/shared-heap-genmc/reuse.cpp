/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

// A single address can be recycled between two cycles. In the stamped
// variant, the high bits identify the publication for the oracle alone.
// They add no synchronization and never participate in root identity.
#include <assert.h>
#include <pthread.h>
#include "hermes/VM/SharedHeap/SharedRootBarrier.h"

namespace {
struct Pending {
  int count;
  int value;
  void insert(int id) {
    value = id;
    count = 1;
  }
  void clear() {
    count = 0;
  }
  int *begin() {
    return &value;
  }
  int *end() {
    return &value + count;
  }
};

hermes::vm::SharedRootBarrier<Pending> barrier;
pthread_mutex_t group = PTHREAD_MUTEX_INITIALIZER;
constexpr unsigned long long encode(unsigned id) {
#if STAMPED
  return (static_cast<unsigned long long>(id) << 32) | 1;
#else
  return 1;
#endif
}

unsigned long long slot = encode(1);
int generation = 1;
bool key;
bool marked;

void *reader(void *) {
  // An unregistered guess is used only for the empty fast path.
  const auto guess = __atomic_load_n(&slot, __ATOMIC_ACQUIRE);
  if (!guess)
    return nullptr;
  pthread_mutex_lock(&group);
  const auto current = __atomic_load_n(&slot, __ATOMIC_ACQUIRE);
  if (current) {
    key = true;
    barrier.acquired(static_cast<int>(current & 1));
    const int expected = generation;
    assert(expected != 0);
#if STAMPED
#if STALE_GUESS
    // Broken control. An address match can hide a change of occupant.
    const auto observed = guess;
#else
    const auto observed = current;
#endif
    assert(static_cast<int>(observed >> 32) == expected);
#endif
    pthread_mutex_unlock(&group);
    assert(generation == expected);
    pthread_mutex_lock(&group);
    key = false;
  }
  pthread_mutex_unlock(&group);
  return nullptr;
}

void *clear(void *) {
  __atomic_store_n(&slot, 0, __ATOMIC_SEQ_CST);
  return nullptr;
}

// The cell is a leaf, so marking it exhausts all its outgoing work.
void cycle() {
  pthread_mutex_lock(&group);
  barrier.begin([] { marked = key; });
  pthread_mutex_unlock(&group);
  if (__atomic_load_n(&slot, __ATOMIC_ACQUIRE))
    marked = true;
  pthread_mutex_lock(&group);
  bool closed =
      barrier.tryClose([](int) { marked = true; }, [] { return true; });
  assert(closed && (!key || marked));
  pthread_mutex_unlock(&group);
  if (!marked) {
    // No reader should still depend on the address as this generation.
    generation = 0;
  }
}
} // namespace

int main() {
  pthread_t a, b;
  pthread_create(&a, nullptr, reader, nullptr);
  pthread_create(&b, nullptr, clear, nullptr);
  cycle();
  if (!marked) {
    pthread_mutex_lock(&group);
    generation = 2;
    marked = true;
    pthread_mutex_unlock(&group);
    // The allocating runtime holds a local box from birth through this
    // store and releases it before the next cycle on this thread.
    __atomic_store_n(&slot, encode(2), __ATOMIC_SEQ_CST);
  }
  cycle();
  pthread_join(a, nullptr);
  pthread_join(b, nullptr);
  assert(!__atomic_load_n(&slot, __ATOMIC_ACQUIRE) || (generation && marked));
  return 0;
}
