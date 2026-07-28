#pragma once

#include <concepts>
#include <optional>
#include <string>
#include <vector>

#include "heap_lens/address.hpp"
#include "heap_lens/concepts.hpp"
#include "heap_lens/value.hpp"

namespace heap_lens {

// Tri-state result for probes that need to distinguish "this type doesn't
// apply, try the next handler" from "this type applies but the read
// failed." Collapsing those two into a single optional<T> would lose the
// distinction the pipeline needs at the collection-decode step: a
// collection whose header can't be read must degrade to an unexpanded
// reference immediately, NOT fall through to the generic object expander.
enum class ProbeStatus { NotApplicable, Unreadable, Ok };

template <typename T>
struct ProbeResult {
    ProbeStatus status = ProbeStatus::NotApplicable;
    T value{};

    static ProbeResult notApplicable() { return ProbeResult{ProbeStatus::NotApplicable, T{}}; }
    static ProbeResult unreadable() { return ProbeResult{ProbeStatus::Unreadable, T{}}; }
    static ProbeResult ok(T v) { return ProbeResult{ProbeStatus::Ok, std::move(v)}; }
};

enum class CollectionKind { Sequence, Mapping };

struct CollectionEntry {
    // Present only for Mapping entries; a Sequence entry has no key.
    std::optional<Address> key;
    Address value;
};

struct Collection {
    CollectionKind kind = CollectionKind::Sequence;
    std::vector<CollectionEntry> entries;
};

// One entry of a generically-expanded object's own attribute table.
struct AttributeMember {
    std::string name;
    Address value;
};

// ObjectModel is runtime-polymorphic (virtual), not a concept: it's
// consulted once per visited node, not per byte, so a vtable call here is
// noise next to the memory reads that dominate a real profile. In exchange
// this buys runtime-swappable models and a stable ABI boundary for a
// compiled engine translation unit. Still templated on Transport, but only
// so a concrete model can hold the one read primitive it needs -- that adds
// one instantiation per transport, not one per (transport, model) pair.
template <MemoryReadable Transport>
class ObjectModel {
public:
    explicit ObjectModel(Transport& io) : io_(io) {}
    virtual ~ObjectModel() = default;

    // Identify the object at addr. nullopt means the identifying read
    // itself failed (torn/unreadable) -- not "unknown but present" type.
    virtual std::optional<std::string> typeName(Address addr) = 0;

    // Reference-only types (functions, modules, type objects, stack
    // frames, weakrefs, ...) that must never be recursed into. This is the
    // single most important pruning step: it keeps the walk inside the
    // data graph instead of wandering into the whole runtime.
    virtual bool isOpaque(const std::string& typeName) const = 0;

    // Decode a leaf value (numbers, bools, strings, byte buffers, ...).
    // Tri-state, like decodeCollection/expandObject: NotApplicable means
    // "not a primitive of this type" (the pipeline continues); Unreadable
    // means it *is* such a primitive but the read failed, which the engine
    // degrades to an unexpanded reference (StopReason::Unreadable) rather
    // than letting a torn scalar read fall through to generic expansion.
    virtual ProbeResult<Value> decodePrimitive(Address addr, const std::string& typeName) = 0;

    // Decode a list/tuple/set/map-shaped collection. NotApplicable means
    // this type isn't a collection at all; Unreadable means it is one but
    // the header/length couldn't be read.
    virtual ProbeResult<Collection> decodeCollection(Address addr, const std::string& typeName) = 0;

    // Read the object's own attribute table (the generic "everything else"
    // case). Tri-state: NotApplicable means the object isn't an
    // expandable-shape at all (-> StopReason::Unexpandable); Unreadable
    // means it is, but a read failed (-> StopReason::Unreadable); Ok
    // carries its attribute members.
    virtual ProbeResult<std::vector<AttributeMember>> expandObject(Address addr, const std::string& typeName) = 0;

protected:
    Transport& io_;
};

template <typename M, typename Transport>
concept ObjectModelLike = MemoryReadable<Transport> && std::derived_from<M, ObjectModel<Transport>>;

} // namespace heap_lens
