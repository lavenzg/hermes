# Shared heap roadmap

This stack targets internal C++ VM support behind HERMES_ENABLE_SHARED_HEAP,
off by default. Start with [cells](../../doc/plans/shared-heap/shared-gccell.md),
[allocation](allocator.md), [boxing](boxing.md), [barriers](barrier.md),
[marking](marking.md) and [verification](marking-implementation.md).

Before exposing the feature, measure store and materialization throughput,
lock wait and hold times, peak pending size, collection latency, and
fragmentation on realistic workloads. Stress many groups, threads and
collector shutdown on supported architectures. Distinguish permanent size
errors from recoverable pressure, and decide bounded allocation retry and
JS error semantics.

Future work includes a public group handle, Workers with cancellable
transit roots, SharedArray JS operations, primitive slot tags, string and
struct representations, compiler fast paths and Atomics. Each reference
entry point must preserve the acquisition protocol. Extend the GenMC
models before introducing RMW operations or weakening any memory order.
