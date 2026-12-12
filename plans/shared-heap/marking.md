# Concurrent incremental-update marking

See [roots](boxing.md), [synchronization](barrier.md) and
[sweeping](allocator.md). The cycle mutex serializes explicit and automatic
collectors. G denotes the group mutex.

```text
                begin under G
        reset bits, seed every key, enable
                       |
                       v
              trace outside G <-----------+
                       |                  |
                       v                  |
              take G, drain pending       |
              mark and enqueue new cells  |
                       |                  |
                       +--- work left ----+  release G
                       |
                    no work
                       v
              disable marking under G
                       |
                 sweep regions
```

Claim a white cell once and schedule its children. Fresh allocations alone
may start marked without scheduling a scan. They start empty. The pending
set deduplicates acquisitions and survives pruning and detach until the
collector drains it. Aborting discards both work sets and forbids sweeping
until a complete cycle has reset and recomputed marks.

## Argument for retention

Every root at close was seeded, registered during marking, or born marked.
All seeded and pending old cells have had their children traced before
close. Consider a reachable marked owner. For each outgoing edge, either
the scan saw its target or a writer supplied an independently protected
target. The same rule covers every store into a skipped newborn. By
induction on path length every cell reachable at close is marked, including
cycles. Extra marks are allowed. After close a new reference can only come
from a retained path, an existing root, or a new allocation.

For example let S point to Y, Y point to Z, and D be scanned while empty.
A reader acquires Y from S, another writer clears S, the reader stores Y
into D and drops its box. Pending must retain Y despite removal, and the
collector must trace Z even if it has already scanned D. The example also
works with D allocated during marking.

Each unsuccessful close claims at least one previously white cell. The
opening heap is finite and allocations start marked. Repeated acquisitions
of the same target cannot force endless retries assuming the collector
eventually obtains G. A descheduled lock owner can still delay other users.
Measure the time to seed roots, wait for G and drain large pending batches.
