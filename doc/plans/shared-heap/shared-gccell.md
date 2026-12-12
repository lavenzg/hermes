# Cells in a shared heap group

A group owns a nonmoving heap. Its runtimes can move and collect their local
objects independently. An address in the shared heap identifies an allocation
until the next sweep that frees it. A shared cell has no edge into a local heap.

```text
 Runtime A          SharedGC group             Runtime B
 local GC                                     local GC
    |                                             |
  box X --------> SharedArray X <--------------- box X
    ^             [empty | ptr Y]                  ^
    :                      |                       :
 weak map                  v                    weak map
 X -> box X          SharedArray Y              X -> box X
```

A SharedGCCell carries a shared CellKind and, in debug builds, a magic value
and group-local allocation ID. It has no forwarding pointer. Its type is
separate from GCCell so the local tracer cannot accidentally move it. The
region supplies its allocated extent. The only concrete type in this stack is
SharedArray, whose immutable length selects a checked allocation size. Each
inline SharedValue is a separately constructed, initially empty, 64-bit
atomic slot. Zero denotes empty. Other supported values are shared pointers.

The visitor dispatches on kind and visits exactly the logical slots. A new
kind must supply a checked size, a constructor that publishes no unprotected
references, and a visitor. Keep cells trivially destructible. Future shared
structs may use a group-owned immutable shape to describe their slots. Shape
lifetime and tracing must be designed before exposing such structs.

See [allocation](../../../plans/shared-heap/allocator.md) and
[boxing](../../../plans/shared-heap/boxing.md).
