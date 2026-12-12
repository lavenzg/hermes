/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

// A permanently rooted source S starts at Y, with Y -> Z -> Y. The
// destination D is either preexisting or born black. A reader moves Y
// into D, a second runtime clears S, and the collector scans concurrently.
// The optional third runtime duplicates the acquisition then detaches.
#include "hermes/VM/SharedHeap/SharedRootBarrier.h"

#include <assert.h>
#include <pthread.h>

namespace {
enum Cell { Empty, Y, Z };

// Only Y can be newly registered. D's own registration is irrelevant to
// the worklist because it is born marked. Include it in the scan exactly
// when it predates the opening snapshot.
struct Pending {
  Cell cell;
  void clear() {
    cell = Empty;
  }
  void insert(Cell value) {
    cell = value;
  }
  Cell *begin() {
    return &cell;
  }
  Cell *end() {
    return &cell + (cell != Empty);
  }
};

hermes::vm::SharedRootBarrier<Pending> barrier;
pthread_mutex_t group = PTHREAD_MUTEX_INITIALIZER;
bool keys[2];
bool closed; // Guarded by group, used only to check post-close reads.
bool marked[3];
bool work; // Only Y has a child that can be white.
unsigned long long source = Y;
unsigned long long destination;
#ifndef BLACK
#define BLACK 0
#endif
bool allocated = !BLACK;

Cell load(unsigned long long *slot) {
  return static_cast<Cell>(__atomic_load_n(slot, __ATOMIC_ACQUIRE));
}

void claim(Cell cell) {
  if (cell == Y && !marked[Y]) {
    marked[Y] = true;
    work = true;
  }
}

void checkRetained() {
  assert(marked[Y]);
  assert(marked[Z]);
}

void *reader(void *arg) {
  const unsigned id = arg != nullptr;
#if BLACK
  if (!id) {
    pthread_mutex_lock(&group);
    allocated = true;
    pthread_mutex_unlock(&group);
  }
#endif
#if SPLIT
  const Cell cell = load(&source);
#endif
  pthread_mutex_lock(&group);
#if !SPLIT
  const Cell cell = load(&source);
#endif
  if (cell) {
    // A reader can acquire and remove its key entirely after close.
    // Check here even if it never writes the destination.
    if (closed)
      checkRetained();
    keys[id] = true;
#if !OMIT
    barrier.acquired(cell);
#endif
  }
  pthread_mutex_unlock(&group);

  if (cell) {
    if (!id)
      __atomic_store_n(&destination, cell, __ATOMIC_SEQ_CST);
    // Prune or detach after the last use, without cancelling pending.
    pthread_mutex_lock(&group);
    keys[id] = false;
    pthread_mutex_unlock(&group);
  }
  return nullptr;
}

void *clear(void *) {
  __atomic_store_n(&source, Empty, __ATOMIC_SEQ_CST);
  return nullptr;
}

void collect() {
  pthread_mutex_lock(&group);
  bool scanDestination = allocated;
  marked[Y] = marked[Z] = false;
  barrier.begin([] {
    if (keys[0] || keys[1])
      claim(Y);
  });
  pthread_mutex_unlock(&group);

  if (scanDestination)
    claim(load(&destination));
  claim(load(&source));
  for (int round = 0; round < 2; ++round) {
    if (work) {
      marked[Z] = true;
      work = false;
    }
    pthread_mutex_lock(&group);
    closed = barrier.tryClose(
        [](Cell cell) {
#if SKIP_CHILD
          marked[cell] = true;
#else
          claim(cell);
#endif
        },
        [] { return !work; });
    if (closed && (keys[0] || keys[1] || load(&source) || load(&destination)))
      checkRetained();
    pthread_mutex_unlock(&group);
    if (closed)
      return;
  }
  assert(false && "one white candidate permits only one retry");
}
} // namespace

int main() {
  pthread_t a, b;
  pthread_create(&a, nullptr, reader, nullptr);
  pthread_create(&b, nullptr, clear, nullptr);
#if THIRD
  pthread_t c;
  pthread_create(&c, nullptr, reader, &c);
#endif
  collect();
  pthread_join(a, nullptr);
  pthread_join(b, nullptr);
#if THIRD
  pthread_join(c, nullptr);
#endif
  // Include stores that happened after the collector's last slot scan.
  if (load(&destination))
    checkRetained();
  return 0;
}
