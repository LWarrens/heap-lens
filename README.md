# heap-lens

heap-lens reads the live object heap of a process you didn't build, can't pause, and can only
observe from the outside - and turns it into a typed, JSON-serializable snapshot you can walk,
diff, or inspect, without stopping the target.

Point it at a root address, get back a tree of decoded values (numbers, strings, collections,
objects). Anywhere the walk had to stop early - a cycle, a depth limit, an unreadable address,
an unsupported type - that spot is a typed sentinel, not a gap. So a consumer can always
tell *absent* from *truncated here, and here's why*, which is the property you need when the
thing you're reading is mutating underneath you.

## Why

If you're debugging, reverse-engineering, or building a tool that needs to *see* what a running
program's data structures actually look like right now - without instrumenting that program,
recompiling it, or pausing it - this gives you a decoded object graph instead of raw bytes.

**Driving a real-time agent.** This is for any program that has to *act* against a live target
based on its actual internal state, when there's no API or test hook exposing that state - a
QA agent asserting on internal state ("did health actually decrease") after driving a native
app with no test hooks, or a dynamic-analysis agent deciding what to probe next in an
unfamiliar binary. The same idea extends to a game bot, RL policy, or LLM-driven agent acting
on real internal state instead of parsed screen pixels. In each case the point is the same:
decisions grounded in the target's *actual* data, without pausing or instrumenting it - either
of which would invalidate the very state being observed.

Every `expand()` call is bounded - depth and collection-entry limits fix its worst case - and
every read underneath it is fallible and, through `CachingTransport`, generation-versioned. That's
what lets the same call support repeated live snapshotting against a target that's never paused.
An agent bumps the cache
generation, takes a fresh bounded snapshot, diffs it against the previous tick - trusting that
a sentinel means "truncated here," never "changed here" - and uses that diff to decide its next
action:

![A real-time loop: an agent bumps CachingTransport's generation, Engine.expand(root) takes a bounded snapshot, the result is diffed against the previous tick, and the diff drives the agent's next action, feeding back into the next bumpGeneration() call](docs/diagrams/usage-agentic-loop.png)

What that buys a tick-driven caller specifically:

- **Controlled per-tick work.** Depth and collection-entry limits stop recursion and container
  expansion from running away - an oversized or pathological structure degrades to
  `DepthLimit`/`CollectionTruncated` sentinels instead of being walked in full. (A single
  object's own attribute count isn't separately capped, so a node with a huge attribute table
  is still expanded whole.)
- **Cheap repeated reads.** `CachingTransport` uses an ARC page cache; `bumpGeneration()` is the
  *only* invalidation signal. By default a page survives one bump before its bytes are
  refreshed (`maxGenerationLag = 1`), so a typical tick loop isn't re-fetching everything every
  generation; set it to `0` if even one generation of staleness is unacceptable, or higher if
  the target changes slowly relative to tick rate.
- **Diffs can distinguish read failure from real change.** A torn read comes back as a distinct
  `$ref`/`unreadable` sentinel, never a silently-substituted null or stale value - so a diffing
  consumer can keep "this field changed" separate from "we failed to read it this tick."
- **Mutation-safe traversal state.** Each `expand()` call gets a fresh traversal context,
  so ancestor-path cycle detection stays correct even as the target's graph mutates tick to
  tick.
- **Abortable mid-walk.** `requestCancel()` is checked once per node, so a walk running long can
  be cut off between nodes instead of blocking the agent's loop.

**Inspecting a live application.** Whether that's a human at a console - the way browser
DevTools gives you a DOM tree for markup - or a hung/misbehaving process you need to triage,
you can pull a structured state dump from it while it's still running. That beats needing a
full core dump or an attached debugger session just to see what its object graph looks like
right now:

![End-to-end pipeline: a live object heap is read through a Transport, decoded through an ObjectModel, walked by Engine.expand(root) into a Value tree, then serialized to a DOM-like inspectable tree](docs/diagrams/usage-pipeline.png)

For example, decoding a game process's `GameState` produces a tree mirroring the live object
graph: an opaque handle (`Renderer`) degrades to a labeled reference instead of being expanded;
a value shared by two parents (`Inventory`, held by both the player and an NPC) is materialized
in full under each one instead of collapsing into a stub; a genuine back-edge (an entity
pointing back to its own `Scene`) becomes a single `Cycle` sentinel instead of an infinite walk:

![A live GameState/Player/Scene/Entity object graph on the left, and the Value tree heap-lens returns on the right, showing an opaque Renderer reference, an Inventory shared by two parents materialized under both, and a back-edge to Scene collapsing to a single Cycle sentinel](docs/diagrams/usage-dom-like-tree.png)

**Other uses**, same read-only/live/typed/diffable properties, different consumer:

- **Replay/timeline tooling.** Capture structured snapshots at intervals to build a semantic
  timeline of state changes - for a game (speedrun/TAS-adjacent tooling), or any process whose
  behavior over time you want to reconstruct - instead of raw memory dumps that need
  re-interpreting after the fact.
- **Defensive integrity/anomaly monitoring.** The same technique that reads a game client's
  state for a bot can read a client's own state to detect tampering or anomalous values - the
  read-only, defensive mirror of the game-hacking association called out below.

## What comes out

Decoding a small graph - a `Node` whose `left` is an int leaf and whose `right` points back to
the node itself - produces this (via `toJson()`, using the toy fixture's tag names):

```json
{"left": 42, "right": {"$cycle": true, "address": "0x7ffde2a01000", "type": "toy.Node"}}
```

Nothing was silently dropped: the back-edge became a `$cycle` sentinel instead of an infinite
walk. An unreadable pointer would instead come back as `{"$ref": true, "reason": "unreadable",
...}`; an oversized collection as `{"$truncated": true, "omittedCount": N}`. Note the outer
object has no `type` field but `$cycle` does: a fully-expanded node's type was only needed to
decide *how* to decode it and isn't retained afterward, while a sentinel for a node the walk
*didn't* open carries `type` because that's the only description of it you get.

`Value::Kind` is the complete output vocabulary - nine value kinds plus four sentinel kinds for
everywhere the walk stops early:

- **Values:** `Null`, `Bool`, `Int`, `Float`, `String`, `Bytes`, `List`, `Map`, `Object`
- **Sentinels:** `UnexpandedReference` (`$ref`), `Cycle` (`$cycle`), `DepthLimit`
  (`$depthLimit`), `CollectionTruncated` (`$truncated`)

## Quickstart

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

Requires a C++20 compiler and CMake ≥ 3.20. This builds the engine and the dependency-free toy
fixture with nothing extra. See [Building](#building) for the other fixture options - CPython,
a genuinely-foreign OS process, an optional Go target - if you want to see the engine decode
something more concrete.

The reference transport (`OpenProcess`/`ReadProcessMemory`) is **Windows-only** today - see
[Scope & non-goals](#scope--non-goals). The engine itself has no OS dependency; only the
foreign-process fixture and its transport do.

## Minimal usage

```cpp
#include "heap_lens/engine.hpp"

// 1. A transport satisfying the MemoryReadable concept (read<T>/readBytes).
MyTransport io = /* ... */;

// 2. An ObjectModel for your target runtime (subclass heap_lens::ObjectModel).
MyObjectModel model(io);

// 3. Walk. Policy (PropertyFilter / TypeHandler) is optional.
heap_lens::Engine<MyTransport> engine(model);
heap_lens::Value snapshot = engine.expand(rootAddress);

std::string json = snapshot.toJson();          // or snapshot.writeJson(os) to stream
```

An `ObjectModel` implements five methods: `typeName`, `isOpaque`, `decodePrimitive`,
`decodeCollection`, and `expandObject`. The tri-state `ProbeResult` returned by the last three
distinguishes *not applicable* (try the next stage) from *unreadable* (a torn read - degrade
to a labeled reference), so a read failure on a live heap is never confused with a type
mismatch. The core decoding methods follow this pattern; below are two of the five, from the
toy fixture (`fixtures/toy/src/toy_object_model.cpp`):

```cpp
ProbeResult<Value> ToyObjectModel::decodePrimitive(Address addr, const std::string& typeName) {
    if (typeName != kIntLeaf) {
        return ProbeResult<Value>::notApplicable();   // not this stage's type; try the next one
    }
    auto leaf = io_.read<ToyIntLeaf>(addr);
    if (!leaf) {
        return ProbeResult<Value>::unreadable();       // it IS an IntLeaf, but the read tore
    }
    return ProbeResult<Value>::ok(Value::integer(leaf->value));
}

ProbeResult<std::vector<AttributeMember>> ToyObjectModel::expandObject(Address addr, const std::string& typeName) {
    if (typeName != kNode) {
        return ProbeResult<std::vector<AttributeMember>>::notApplicable();
    }
    auto node = io_.read<ToyNode>(addr);
    if (!node) {
        return ProbeResult<std::vector<AttributeMember>>::unreadable();
    }
    std::vector<AttributeMember> members;
    if (!heap_lens::isNull(addressOfPtr(node->left)))  members.push_back({"left",  addressOfPtr(node->left)});
    if (!heap_lens::isNull(addressOfPtr(node->right))) members.push_back({"right", addressOfPtr(node->right)});
    return ProbeResult<std::vector<AttributeMember>>::ok(std::move(members));
}
```

`decodeCollection` follows the same shape for list/tuple/map-like types; `typeName` and
`isOpaque` are usually one `switch` and one comparison. See
[fixtures/toy/src/toy_object_model.cpp](fixtures/toy/src/toy_object_model.cpp) for the full,
five-method model that produced the JSON above.

## How it's built

heap-lens separates three concerns most tools fuse together - how to read bytes
(**Transport**), what a given address decodes to (**ObjectModel**), and what you actually want
out of that (**Policy**) - behind an engine whose pipeline, cycle detection, and sentinel
emission stay fixed no matter which of the three you swap. Transport, the one called on every
byte, is a compile-time concept; ObjectModel and Policy, consulted once per node rather than
once per byte, are ordinary virtual interfaces. It also uses ancestor-path cycle
detection rather than a global visited-set, so a value shared by two parents is materialized
under both instead of collapsing into a stub the second time it's seen. The rationale, the
per-node decode pipeline, and how this compares to memflow/drgn/ClrMD/py-spy and friends are in
[docs/DESIGN.md](docs/DESIGN.md).

## Building

Build options:

- `HEAP_LENS_BUILD_TOY_FIXTURE` (ON) - the hand-built C-struct proof fixture.
- `HEAP_LENS_BUILD_CPYTHON_FIXTURE` (OFF) - an in-process CPython 3.13 fixture; needs Python
  3.13 development libraries. Turn it ON to see the engine decode a real CPython heap.
- `HEAP_LENS_BUILD_FOREIGN_PROCESS_FIXTURE` (ON on Windows) - the genuinely-foreign-process
  fixture, reading a separate OS process's memory via `OpenProcess`/`ReadProcessMemory`.
- `HEAP_LENS_BUILD_FOREIGN_PROCESS_GO_FIXTURE` (OFF) - an additional Go-language target
  process, proving the same `ObjectModel`/`Transport` pair decodes a graph built by a
  different runtime unchanged; needs a Go toolchain, auto-disables with a warning if
  `HEAP_LENS_GO_EXECUTABLE` can't be found.
- `HEAP_LENS_BUILD_TESTS` (follows `BUILD_TESTING`) - the test binaries.

### Dependencies

The engine is fully dependency-free, and nothing is vendored. `CachingTransport`
(`engine/include/heap_lens/caching_transport.hpp`) is templated on its resident-page map -
`CachingTransport<Inner, NodeMap = std::unordered_map<Address, CachingTransportNode>>` - so the
default build touches nothing beyond the standard library. A caller who wants a more
cache-friendly open-addressing map on that hot path supplies their own, e.g.
[`ankerl::unordered_dense::map`](https://github.com/martinus/unordered_dense), as the explicit
second template argument: `CachingTransport<MyTransport, ankerl::unordered_dense::map<heap_lens::Address, heap_lens::CachingTransportNode>>`.
This repo neither vendors nor references that dependency itself - it's an opt-in the caller makes
on their own include path, not something this header auto-detects.

### Consuming as a library

```sh
cmake --install build --prefix /your/prefix
```

then, downstream:

```cmake
find_package(heap_lens CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE heap_lens::engine)
```

## Scope & non-goals

Two things worth knowing before you adopt this:

1. Reading another process's live memory carries a game-hacking association, because that's a
   common use. The broadly useful framing - and the one this project leads with - is
   **debugging, observability, reverse engineering, and machine perception of running
   programs**. It's the same technique debuggers and profilers already use.
2. The reference transport today is **Windows-only** (`NtReadVirtualMemory`/
   `ReadProcessMemory`). Nothing in the engine requires that; making transport pluggable (core
   dumps, minidumps, Linux `process_vm_readv`, raw struct blobs) is a design goal, not a
   current property.

**Not goals:** modifying the target, defeating anti-tamper, or anything requiring the target
to cooperate. This is a *read-only observer*.

## License

Dual-licensed under **MIT OR Apache-2.0** (SPDX: `MIT OR Apache-2.0`). You may use this
software under the terms of either license. See [`LICENSE-MIT`](LICENSE-MIT) and
[`LICENSE-APACHE`](LICENSE-APACHE).
