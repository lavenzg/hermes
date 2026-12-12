# Root registration barrier

The barrier applies at the transition from a shared edge to a runtime root.
The collector retains the graph reachable at marking close. Edges deleted
before the scan need no log. Future weak references and snapshot APIs must
be reviewed against this guarantee.

| Operation | Protection |
| --- | --- |
| Begin | Under G reset old marks, seed all map keys and enable marking |
| New root | Under G register and, while marking, insert into pending |
| Hit | The existing key is already covered |
| Store | Keep both boxes rooted through one sequentially consistent atomic store |
| Remove or detach | Under G remove keys, leaving seeded and pending work intact |
| Close | Under G drain pending and disable marking only if work is empty |

The group mutex G orders every root change with both boundaries. Opening
must cover all maps together. With a staggered snapshot a writer could
store a previously held target into a fresh marked cell and prune its key
before its map was scanned. Neither the key nor the edge would be traced.

## Memory ordering

Trace and materialize pointers using acquire loads. A store publishes the
initialized cell with release semantics supplied by seq_cst. Root removal
is sequenced after the store. When removal precedes the opening snapshot,
unlock and lock of G make the store happen before the collector scan. The
scan therefore reads that store or a later modification. Otherwise the
target is independently covered by a seeded key, a pending key, or birth.

After close a cold read under G of a scanned slot happens after that scan.
Atomic read-read coherence precludes reading an earlier overwritten value.
A slot in a fresh cell starts empty and all reference stores require an
independently protected target. A live hit already has its own protection.
Cross-thread handoff must preserve these edges. Test address reuse across
cycles. Retain these orders until any weaker variant has its own argument.

The lock order is cycle mutex then G. Never wait for runtime cooperation,
run JS, allocate a local wrapper, or join the collector while holding G.
The collector owns the private worklist and marks old cells. Allocation
and root changes may wait during bitmap reset and root seeding. Ordinary
rooted stores and local execution need no global safepoint.
