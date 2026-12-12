# Local identity and protected acquisition

A Runtime joins at creation. It keeps its SharedGC alive until local shutdown
and finalizers finish. Detach under the group mutex G before destroying map
storage. The collector may copy keys under G and retain only cell addresses
after unlocking. It never touches weak values.

Each runtime has one canonical live BoxedSharedObject per shared address.
The box is opaque, nonextensible, and has a null prototype. Its shared
pointer lies outside local GC metadata. Local GC updates or clears weak map
values. The runtime lazily prunes dead keys under G. Until then even a dead
box's key retains the cell. Every structural change uses G. Only the runtime
thread resolves a weak hit, using the local weak read barrier.

## Slot access

Call `SharedArray::getElement`, `setElement` or `clearElement` with a runtime,
a rooted owner and an index. The array checks the index against its length
and selects the actual inline slot. A future SharedStruct can use a field
key and a different layout. Neither the runtime nor the root barrier needs
to know how a cell locates a slot.

The common helper checks that the owner is registered in the calling
runtime and has the expected cell kind before accessing its layout. Only
the owner is subject to this kind check. A target can be any registered
shared cell. The caller keeps the owner rooted across the operation, so
the slot address stays valid even if local GC moves the box.

```text
read(rooted owner, key)
  |-- invalid owner, kind or key -----> reject
  |-- empty --------------------------> empty
  |-- existing live local box --------> return rooted result
  +-- miss -> discard speculative pointer
              prepare a rooted local wrapper, possibly running local GC
              prune dead entries
              lock G
                reload the owner's actual slot
                empty / existing identity / bind and register new key
              unlock G and return
```

Never dereference a speculative miss. A copy from an earlier read cannot
serve as the slot to reload. A fresh allocation also prepares the box
before taking G and publishes its key in the allocation critical
section. On failure the unused local box is collectible.

Registration records the runtime in a non-GC pointer on the local box.
This costs one pointer per wrapper. Only a dead box can lose its key while
the runtime is attached, so a strongly rooted box with that registration
still has a key. Moving the box preserves its registration.

Stores check that both registrations match the attached runtime and keep
strong local handles through the store. Clear needs only the owner. Raw
cell and slot access for tracing and isolated tests confers no permission
to publish a reference. No native helper, initialization path, compiler
fast path or future bulk copy may turn a saved unboxed address into a
root or a store operand.

Future exchanges must register the actual returned reference under G in
the same operation, with resources reserved before an irreversible update.
A queued message needs a group-owned transit root installed before sender
release and dropped after receiver registration or on cancellation.
