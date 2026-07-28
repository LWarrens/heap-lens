# Design notes

This document covers the *why* behind heap-lens's architecture - the parts a first-time user
doesn't need in order to get something running, but that matter once you're extending an
`ObjectModel`, tuning `Policy`, or deciding whether this is the right tool for a job. For "how
do I use this," see the [README](../README.md).

## The three axes

The whole design separates three concerns most tools fuse together. The engine - pipeline
order, cycle detection, depth budgeting, sentinel emission - never changes when you swap any
one of them:

![The three axes - Transport, ObjectModel, and Policy plug into the engine, which is invariant across every swap](diagrams/architecture-axes.png)

| Axis | Question | C++ mechanism |
|------|----------|---------------|
| **Transport** | How do I read `N` bytes at address `X`? | a C++20 concept (`MemoryReadable`) - the hot path, monomorphized and inlined |
| **ObjectModel** | Given an address, what *is* this and what does it point to? | a virtual interface - consulted once per node, runtime-swappable |
| **Policy** | Of what I *can* decode, what do I *want*, and how is it shaped? | virtual hooks (`PropertyFilter`, `TypeHandler`) - defaults are no-ops |

Every early stop is a typed node: `Cycle`, `DepthLimit`, `CollectionTruncated{omittedCount}`,
or an `UnexpandedReference` carrying a `StopReason` (`Opaque`, `IgnoredType`, `Unreadable`,
`Unexpandable`, `ContainerHeaderUnreadable`).

## How a node gets decoded

Each address passes through an ordered pipeline - cheapest and most certain checks first, the
expensive generic fallback last. The first stage that produces a value wins; every other stage
degrades to a labeled sentinel instead of silently dropping the node:

![The per-node decode pipeline: cancellation, type identification, cycle check, opaque short-circuit, primitive decode, depth limit, collection decode, custom type handler, then generic object expansion - every declined path produces a labeled sentinel, never a silent drop](diagrams/pipeline.png)

## Ancestor-path cycle detection

Most graph walkers dedupe against a single global "visited" set - simple, but it collapses a
shared object's second reference into an empty stub, destroying real pointer topology. heap-lens
instead tracks only the *current root→node path*: a cycle exists only if a node is on its own
ancestor path, so a DAG node shared by two parents is materialized in full under each one, and
only genuine back-edges get cut:

![Comparing global-visited-set cycle detection, which collapses a shared node S into an empty stub the second time it's reached, against heap-lens's ancestor-path detection, which expands S fully under every parent while still catching a genuine self-referential cycle](diagrams/cycle-detection.png)

The cost is that a shared object is decoded more than once (bounded by the depth budget and the
opaque/ignore filters). The payoff is a snapshot that faithfully reflects pointer topology, which
is the entire point of perceiving a heap rather than just dumping reachable objects.

## Scope, in more detail

What's genuinely distinctive here is the *combination*, not the individual parts: a
general-purpose, plugin-driven, cycle-safe, depth-budgeted, snapshot-tolerant object-graph
materializer that runs against a **live external process**, without stopping it, and emits a
truncation-annotated, typed projection on demand. The individual ingredients each exist elsewhere -
memory scanners (Cheat Engine, ReClass.NET), heap/GC walkers, debugger pretty-printers,
single-language profilers like py-spy. What's thin on the ground is the union: *live, typed,
extensible, interactive-rate perception of a foreign heap.* Call this distinctive and
under-served, not unique.

## Prior art

Mapping existing open-source tools onto the three axes (transport / object model / automated
cycle-safe projection) shows each occupies one or two, none all three - the case *for* this
project, not against it:

| Project | Transport | Object model | Automated cycle-safe / labeled projection | Gap vs. this |
|---------|-----------|--------------|-------------------------------------------|--------------|
| **memflow** | Pluggable (live, VM, dumps) ✅ | OS-level only (processes, modules) | ✗ | No language-runtime object graph. Would make a good *transport backend* for this engine. |
| **drgn** (Meta) | Live + core dumps ✅ | From DWARF debug info ✅ | User-scripted walks; not an automated materializer | Debug-info dependent; no depth-budgeted, sentinel-labeled auto-projection. |
| **ClrMD** (Microsoft) | Live + dumps ✅ | Full typed heap ✅ | Enumerates objects/refs | **.NET-only**; object model not pluggable. |
| **Volatility / Rekall / MemProcFS** | Dumps (mostly) ✅ | OS kernel structures, profile plugins | ✗ (forensics queries) | Targets the OS, not language heaps. |
| **ReClass.NET / Cheat Engine** | Live ✅ | Manual / byte-level | ✗ | Interactive struct reconstruction, no automated typed graph. |
| **py-spy** | Live ✅ | CPython, call stacks only | ✗ | Single-language, stacks not object graph, not extensible. |
| **Eclipse MAT / VisualVM** | Heap dumps | JVM, full graph ✅ | Static analysis | Single runtime, post-mortem, not live/pluggable. |

Among the surveyed tools, none combine a pluggable transport, a pluggable object model, *and*
an automated cycle-safe, depth-budgeted, truncation-labeled projection of a **live** target - a
gap this engine sits in. Closest neighbors are **memflow** (has the transport plugins, lacks the
typed graph) and **ClrMD**/**drgn** (have the typed graph, lack the pluggable model or the
automated projection): *the typed-object-graph layer that memflow/drgn/ClrMD each only give you
for one target.*

## References

Two of the engine's algorithmic choices are drawn from published work rather than invented
ad hoc:

- **Ancestor-path cycle detection** (`TraversalContext::onAncestorPath`) uses O(1) on-stack
  marking, the same technique behind classic DFS-based graph algorithms (white/gray/black
  coloring, strongly-connected-component detection): R. Tarjan, ["Depth-First Search and
  Linear Graph Algorithms"](https://doi.org/10.1137/0201010), *SIAM Journal on Computing*
  1(2), 1972.
- **`CachingTransport`'s eviction policy** is ARC, chosen for scan-resistance under a
  traversal workload that mixes one-time large sweeps with frequently-revisited hot pages:
  N. Megiddo and D. S. Modha, ["ARC: A Self-Tuning, Low Overhead Replacement
  Cache"](https://www.usenix.org/conference/fast-03/arc-self-tuning-low-overhead-replacement-cache),
  *USENIX FAST*, 2003.
