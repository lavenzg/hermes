/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

// Plain constructor writes must become visible through the slot alone.
#include <assert.h>
#include <pthread.h>

namespace {
unsigned long long slot;
int length;
unsigned char marks;

void *allocate(void *) {
  __atomic_fetch_or(&marks, 1, __ATOMIC_RELAXED);
  length = 3;
  __atomic_store_n(&slot, 1, __ATOMIC_SEQ_CST);
  return nullptr;
}

void *scan(void *) {
  __atomic_fetch_or(&marks, 2, __ATOMIC_RELAXED);
  if (__atomic_load_n(&slot, __ATOMIC_ACQUIRE)) {
    assert(length == 3);
    assert(__atomic_load_n(&marks, __ATOMIC_RELAXED) & 1);
  }
  return nullptr;
}
} // namespace

int main() {
  pthread_t writer, collector;
  pthread_create(&writer, nullptr, allocate, nullptr);
  pthread_create(&collector, nullptr, scan, nullptr);
  pthread_join(writer, nullptr);
  pthread_join(collector, nullptr);
  assert(marks == 3);
  return 0;
}
