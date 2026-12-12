# Allocation and sweep

The budget counts mapped bytes in the group. Use aligned 64 KiB segments.
Each bucket through 8 KiB has a list of fixed-stride segments. The first
sizes are exact at heap alignment, then four buckets per power of two bound
rounding waste. Larger cells have a dedicated contiguous region. All cell
starts fit within the first segment of their region.

```text
| header, allocation bits, atomic mark bits | slot 0 | slot 1 | ... |
                                            ^ stride ^
| header and bits |          one large cell spanning segments       |
```

The allocation bitmap is indexed by slot. The mark bitmap is indexed by
aligned address within the segment. Small adjacent allocations and tracing
can update different bits of one word concurrently, so setting a bit uses an
atomic read-modify-write. Mark bits carry no publication ordering for cell
contents. The [slot protocol](barrier.md) provides that ordering.

Each concrete kind defines its own size calculation. `makeBoxed<T>` uses
the same arguments for that calculation and construction. Only registered
shared kinds may use this path. For an array the argument is its length.
Check length, size and alignment before narrowing. Refuse impossible sizes,
exhaustion and failed mappings with an empty handle. Under the group mutex
reserve space, construct the object, mark it and bind the preallocated box
before returning. A fresh cell survives a sweep even between marking close
and sweep. The next cycle resets marks under the mutex.

A single sweeper claims one region at a time under the mutex. Allocators
skip a claimed region. Compute occupancy outside the mutex, rewind the free
hint and rejoin the available list or unlink an empty region under the
mutex. Release empty mappings outside the critical section. Reused slots
must be fully initialized before exposure. A partial mark never authorizes
a sweep. The last group owner joins the background collector and finishes
with an empty root set.

## Optional background collection

Allocation, pruning at least one key, and detachment arm the timer.
Footprint growth and failed reservations can also make a collection due.
Update the next footprint threshold under the allocation mutex so a
concurrent reservation sees the correct threshold after an explicit cycle.
Clamp timer gaps to zero through one year before converting to clock ticks.

An ordinary rooted store or clear keeps its single atomic slot write.
If only a slot changes, garbage from the old edge can remain until another
trigger or explicit collection. This affects reclamation latency.
