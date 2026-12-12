# Implementation and verification

Build in dependency order. Every step includes its own tests.

1. Gate the VM and generated code together. Introduce the distinct cell
   type, atomic slots, regions, typed construction, sweep and fixed arrays.
2. Add the local wrapper, group membership, weak identity map, boxed
   allocation and rooted writes.
3. Add slot visitation, transitive tracing, opening snapshot and pending
   barrier. Route cold reads through protected registration. Close marking
   and implement serialized collection.
4. Check reachability independently in slow debug builds. Order shutdown
   and add the optional footprint, exhaustion and timer driven collector.
5. Check the protocol with GenMC under RC11 and IMM.

Exercise boundary interleavings with deterministic hooks. Cover weak-value
clearing, incorrect owner kinds, out-of-range keys, local GC during a
slot reload, loss of the sole edge during acquisition, writes into scanned and
newborn destinations, detach, duplicate acquisition, unreachable cycles,
abort and reuse. At successful close, re-trace while the group mutex still
protects the root set. Verify key allocation after sweep. Compare the flag-off VM with the base. Run the runtime tests
and check-hermes in both configurations and exercise sanitizers.

## Bounded verification

Run the [GenMC driver](../../tools/shared-heap-genmc/run.py) from the
repository root once the model commit is applied. It pins the checker
revision and runs RC11 and IMM with the production root barrier template.

```sh
python3 tools/shared-heap-genmc/run.py --genmc /path/to/genmc --logs /tmp/shared-heap-genmc
```

| Workload | Mutators | Cycles | What to check |
| --- | ---: | ---: | --- |
| Existing or newborn destination | 2 | 1 | Move Y from a rooted source to another array while the source is cleared. Retain Y and its child Z at close and on later reads. |
| Duplicate acquisition | 3 | 1 | A third runtime can acquire Y and detach without ever writing it. |
| Address reuse | 2 | 2 | A reader can pause across reclamation and reuse of the same address. Repeat with a generation stamp for validation only. |
| Publication | 1 | 1 | Publish constructor writes while a collector marks an adjacent bit in the same byte. |

The first two workloads reduce the graph to two owners and a Y–Z cycle.
Only Y can enter pending, so at most two close attempts are needed. The
reuse workload has one slot and a leaf. Its stamped variant embeds the
generation in the same atomic operation and uses only the address for
registration. The models use fixed storage and explicit key removal in
place of the allocator and local GC.

Run negative controls that omit pending insertion, split acquisition from
registration, skip child tracing, or accept the identity from a stale
guess. Each must reach its specific failing assertion. Record the checker
revision, memory model, bounds, executions and failing traces. Incomplete
exploration is inconclusive.
A bounded check covers only the represented paths and does not establish
correctness of the entire VM or unbounded progress.
