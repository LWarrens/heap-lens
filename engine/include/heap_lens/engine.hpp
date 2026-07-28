#pragma once

#include <algorithm>
#include <atomic>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "heap_lens/address.hpp"
#include "heap_lens/concepts.hpp"
#include "heap_lens/node_visitor.hpp"
#include "heap_lens/object_model.hpp"
#include "heap_lens/policy.hpp"
#include "heap_lens/traversal_context.hpp"
#include "heap_lens/value.hpp"

namespace heap_lens {

// The transport-agnostic, object-model-agnostic, policy-agnostic traversal
// engine. Transport is the only compile-time axis (a concept); ObjectModel
// and Policy are runtime-polymorphic references/pointers, so the same
// compiled Engine<Transport> can be pointed at different models or
// policies without recompiling. PropertyFilter and TypeHandler are optional
// (nullptr means include everything, handle nothing generically).
template <MemoryReadable Transport>
class Engine {
public:
    Engine(ObjectModel<Transport>& model,
           EngineConfig config = {},
           PropertyFilter* filter = nullptr,
           TypeHandler<Transport>* typeHandler = nullptr)
        : model_(model), config_(std::move(config)), filter_(filter), typeHandler_(typeHandler) {}

    // Produce a labeled projection rooted at addr. A fresh TraversalContext
    // per call means the ancestor path, depth counter, and type-name cache
    // never leak between two expand() calls -- necessary on a live,
    // mutating heap where the same address may hold a different object
    // between one scan and the next.
    Value expand(Address root) {
        TraversalContext ctx(config_, &cancelFlag_);
        return visitNode(root, ctx);
    }

    // Checked once per node, at the top of the pipeline, so a long walk can
    // be abandoned promptly between nodes.
    void requestCancel() { cancelFlag_.store(true, std::memory_order_relaxed); }
    void resetCancel() { cancelFlag_.store(false, std::memory_order_relaxed); }

private:
    // Adapts private recursion back into the transport-free NodeVisitor
    // interface so policy hooks can recurse without depending on Transport.
    class RecursionAdapter final : public NodeVisitor {
    public:
        RecursionAdapter(Engine& engine, TraversalContext& ctx) : engine_(engine), ctx_(ctx) {}
        Value visit(Address addr) override { return engine_.visitNode(addr, ctx_); }

    private:
        Engine& engine_;
        TraversalContext& ctx_;
    };

    Value visitNode(Address addr, TraversalContext& ctx) {
        // RAII depth counter, unwinds on every return path including
        // exceptions.
        TraversalContext::DepthGuard depthGuard(ctx);
        if (ctx.cancelled()) {
            throw TraversalCancelled{};
        }

        // Shared by every "a read failed" exit below -- the same
        // unreadable-reference shape recurs once a type (or its synthetic
        // placeholder) is known.
        auto unreadable = [&](const std::string& forType) {
            return Value::unexpandedReference(addr, forType, StopReason::Unreadable);
        };

        // Type identification, cached per-scan (TraversalContext owns why
        // the cache can't outlive one walk). Only successful resolutions
        // are cached -- a torn read isn't assumed to fail again on a
        // moving target.
        std::string typeName;
        if (auto cached = ctx.cachedTypeName(addr)) {
            typeName = std::move(*cached);
        } else {
            auto resolved = model_.typeName(addr);
            if (!resolved) {
                // Identifying read itself failed; too early to know a real
                // type name, so this carries a synthetic placeholder.
                return unreadable("<unreadable>");
            }
            typeName = *resolved;
            ctx.cacheTypeName(addr, typeName);
        }

        // Ancestor-path cycle check -- only a true back-edge (a node on its
        // own ancestor path) produces a cycle sentinel; a shared DAG node
        // is materialized in full under every parent that reaches it.
        if (ctx.onAncestorPath(addr)) {
            return Value::cycle(addr, typeName);
        }

        // RAII pop covers every return below, including early returns and
        // exceptions.
        TraversalContext::PathGuard pathGuard(ctx, addr);

        // Caller-elected exclusion (policy) -- still labeled, never
        // silently dropped, same shape as the opaque short-circuit below.
        if (filter_ != nullptr && filter_->shouldIgnoreType(typeName)) {
            return Value::unexpandedReference(addr, typeName, StopReason::IgnoredType);
        }

        // Opaque-type short-circuit: the single most important pruning
        // step, stopping the walk from wandering out of the data graph
        // into the whole runtime.
        if (model_.isOpaque(typeName)) {
            return Value::unexpandedReference(addr, typeName, StopReason::Opaque);
        }

        // Primitive decode, deliberately before the depth check so a plain
        // leaf value always resolves even at the depth boundary -- the
        // budget only ever truncates structure.
        {
            auto primitive = model_.decodePrimitive(addr, typeName);
            if (primitive.status == ProbeStatus::Unreadable) {
                return unreadable(typeName);
            }
            if (primitive.status == ProbeStatus::Ok) {
                return std::move(primitive.value);
            }
        }

        if (ctx.currentDepth() > ctx.depthLimitFor(typeName)) {
            return Value::depthLimit(addr, typeName);
        }

        // A container whose header can't be read degrades to an
        // unexpanded reference rather than falling through to the custom
        // handler or generic expansion.
        auto collection = model_.decodeCollection(addr, typeName);
        if (collection.status == ProbeStatus::Unreadable) {
            return Value::unexpandedReference(addr, typeName, StopReason::ContainerHeaderUnreadable);
        }
        if (collection.status == ProbeStatus::Ok) {
            return expandCollection(collection.value, ctx);
        }

        // Shared by the two policy hooks below: both let a handler recurse
        // back into visitNode without depending on Transport.
        RecursionAdapter recurse(*this, ctx);

        // Custom type handler (policy), tried before the expensive generic
        // fallback.
        if (typeHandler_ != nullptr && typeHandler_->canHandle(typeName)) {
            if (auto handled = typeHandler_->tryHandleType(addr, typeName, recurse)) {
                return std::move(*handled);
            }
            // canHandle() said yes but tryHandleType() declined: fall
            // through to generic expansion rather than treating this as
            // terminal.
        }

        // Generic object expansion: read the object's own attribute table.
        auto members = model_.expandObject(addr, typeName);
        if (members.status == ProbeStatus::Unreadable) {
            return unreadable(typeName);
        }
        if (members.status == ProbeStatus::NotApplicable) {
            return Value::unexpandedReference(addr, typeName, StopReason::Unexpandable);
        }
        std::vector<Value::Member> built;
        built.reserve(members.value.size());
        for (const auto& member : members.value) {
            // Self-reference guard, independent of the ancestor-path cycle
            // check: an attribute pointing at its own owner is skipped.
            if (member.value == addr) {
                continue;
            }
            if (filter_ != nullptr && !filter_->shouldIncludeProperty(member.name)) {
                continue;
            }
            built.push_back(Value::Member{member.name, visitNode(member.value, ctx)});
        }
        Value result = Value::object(std::move(built));

        // Enrich the just-built object (policy) without a second traversal
        // pass.
        if (typeHandler_ != nullptr) {
            typeHandler_->afterExpand(result, addr, typeName, recurse);
        }
        return result;
    }

    Value expandCollection(const Collection& collection, TraversalContext& ctx) {
        const std::size_t total = collection.entries.size();
        // (std::min) is parenthesized to suppress function-like macro
        // expansion when a consumer includes <windows.h> without NOMINMAX,
        // which defines min/max macros that clobber std::min/std::max.
        const std::size_t limit = (std::min)(total, ctx.maxCollectionEntries());
        // Any entries past the budget are NOT silently sliced away (that
        // would violate the "never silently dropped" contract): the count
        // omitted is carried as a labeled CollectionTruncated node appended
        // as the final element, so a consumer sees exactly where and by how
        // much the collection was cut.
        const std::size_t omitted = total - limit;
        if (collection.kind == CollectionKind::Mapping) {
            std::vector<Value::MapEntry> entries;
            entries.reserve(limit + (omitted > 0 ? 1 : 0));
            for (std::size_t i = 0; i < limit; ++i) {
                const CollectionEntry& entry = collection.entries[i];
                Value key = entry.key ? visitNode(*entry.key, ctx) : Value::null();
                entries.push_back(Value::MapEntry{std::move(key), visitNode(entry.value, ctx)});
            }
            if (omitted > 0) {
                // Trailing labeled entry: the truncation marker sits in the
                // key slot (with a null value) so it is unambiguously not a
                // real key/value pair.
                entries.push_back(Value::MapEntry{Value::collectionTruncated(omitted), Value::null()});
            }
            return Value::map(std::move(entries));
        }
        std::vector<Value> items;
        items.reserve(limit + (omitted > 0 ? 1 : 0));
        for (std::size_t i = 0; i < limit; ++i) {
            items.push_back(visitNode(collection.entries[i].value, ctx));
        }
        if (omitted > 0) {
            items.push_back(Value::collectionTruncated(omitted));
        }
        return Value::list(std::move(items));
    }

    ObjectModel<Transport>& model_;
    EngineConfig config_;
    PropertyFilter* filter_;
    TypeHandler<Transport>* typeHandler_;
    std::atomic<bool> cancelFlag_{false};
};

} // namespace heap_lens
