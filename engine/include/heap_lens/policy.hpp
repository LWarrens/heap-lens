#pragma once

#include <concepts>
#include <optional>
#include <string>

#include "heap_lens/address.hpp"
#include "heap_lens/concepts.hpp"
#include "heap_lens/node_visitor.hpp"
#include "heap_lens/value.hpp"

namespace heap_lens {

// Consulted once per node/member, not per byte, so virtual dispatch is fine
// here. Not templated on Transport: it only inspects already-resolved
// strings, never reads memory. Defaults are no-ops (include everything,
// ignore nothing), so the engine runs correctly with no PropertyFilter at
// all (a null pointer).
class PropertyFilter {
public:
    virtual ~PropertyFilter() = default;

    virtual bool shouldIncludeProperty(const std::string& key) const {
        (void)key;
        return true;
    }

    virtual bool shouldIgnoreType(const std::string& typeName) const {
        (void)typeName;
        return false;
    }
};

template <typename P>
concept PropertyFilterLike = std::derived_from<P, PropertyFilter>;

// A chance to decode a domain type specially, after the built-in collection
// decoder declines and before the generic attribute-table fallback.
// Templated on Transport since a concrete handler may need to read raw
// bytes. Defaults are no-ops, so an engine with no TypeHandler behaves like
// one with a handler that never fires.
template <MemoryReadable Transport>
class TypeHandler {
public:
    explicit TypeHandler(Transport& io) : io_(io) {}
    virtual ~TypeHandler() = default;

    virtual bool canHandle(const std::string& typeName) const {
        (void)typeName;
        return false;
    }

    // Returning nullopt here (even when canHandle() returned true) falls
    // back to generic object expansion, not to an unexpanded reference --
    // the handler is a policy override on the generic path, not a
    // guarantee.
    virtual std::optional<Value> tryHandleType(Address addr, const std::string& typeName, NodeVisitor& recurse) {
        (void)addr;
        (void)typeName;
        (void)recurse;
        return std::nullopt;
    }

    // Enrich the just-built object with computed/derived children, without
    // a second traversal pass.
    virtual void afterExpand(Value& built, Address addr, const std::string& typeName, NodeVisitor& recurse) {
        (void)built;
        (void)addr;
        (void)typeName;
        (void)recurse;
    }

protected:
    Transport& io_;
};

template <typename H, typename Transport>
concept TypeHandlerLike = MemoryReadable<Transport> && std::derived_from<H, TypeHandler<Transport>>;

} // namespace heap_lens
