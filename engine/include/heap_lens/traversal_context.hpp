#pragma once

#include <atomic>
#include <cstddef>
#include <exception>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "heap_lens/address.hpp"

namespace heap_lens {

// Depth budget: a global default with optional per-type overrides. Neither
// Transport- nor ObjectModel-specific, so this lives independently of the
// Engine template.
struct EngineConfig {
    std::size_t defaultDepthLimit = 32;
    std::unordered_map<std::string, std::size_t> perTypeDepthLimit;

    // "Bounded everything": a corrupt or mid-mutation length field can't
    // send the walk into a huge or unbounded loop over collection entries.
    std::size_t maxCollectionEntries = 10'000;
};

// Thrown to unwind an entire walk when cooperative cancellation fires.
struct TraversalCancelled : std::exception {
    const char* what() const noexcept override { return "heap_lens traversal cancelled"; }
};

// Scoped state for a single expand() call: the ancestor path (for cycle
// detection), the current depth counter, and the cooperative cancel flag.
// Deliberately not a global "visited" set -- that would collapse a shared
// object's second reference into a stub instead of materializing it in
// full. Tracking only the current root->node path means a cycle exists
// only if a node is on its own ancestor path, so DAG sharing is preserved
// and only genuine back-edges get cut. Not templated on Transport; it never
// reads memory.
class TraversalContext {
public:
    TraversalContext(const EngineConfig& config, std::atomic<bool>* cancelFlag)
        : config_(config), cancelFlag_(cancelFlag) {}

    bool cancelled() const {
        return cancelFlag_ != nullptr && cancelFlag_->load(std::memory_order_relaxed);
    }

    std::size_t currentDepth() const { return depth_; }

    // True only if addr is on the *current* root->node path, not "seen
    // anywhere in the scan" -- the same on-stack marking classic DFS cycle
    // detection uses (a node is "gray" for exactly its PathGuard's
    // lifetime). O(1) set lookup rather than scanning an ordered path.
    bool onAncestorPath(Address addr) const {
        return onPath_.find(addr) != onPath_.end();
    }

    std::size_t depthLimitFor(const std::string& typeName) const {
        auto it = config_.perTypeDepthLimit.find(typeName);
        return it != config_.perTypeDepthLimit.end() ? it->second : config_.defaultDepthLimit;
    }

    std::size_t maxCollectionEntries() const { return config_.maxCollectionEntries; }

    // Per-scan Address -> typeName cache. Deliberately scoped to a single
    // expand() call: on a live, mutating heap, an address can hold a
    // *different* object between one scan and the next, so a cache that
    // outlived the scan would hand back a stale type name for a reused
    // slot. Only successful resolutions are cached -- a torn read isn't
    // assumed to fail again on a moving target. A cross-scan cache (type
    // identity is stable for the life of the process) would be a property
    // of the ObjectModel, not of this per-walk context.
    std::optional<std::string> cachedTypeName(Address addr) const {
        auto it = typeNameCache_.find(addr);
        if (it == typeNameCache_.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    void cacheTypeName(Address addr, std::string typeName) {
        typeNameCache_.emplace(addr, std::move(typeName));
    }

    // Increments the depth counter for the lifetime of one visitNode()
    // call. Scoped independently of PathGuard below: the counter advances
    // for every node entered, including one that turns out to close a
    // cycle.
    class DepthGuard {
    public:
        explicit DepthGuard(TraversalContext& ctx) : ctx_(ctx) { ++ctx_.depth_; }
        ~DepthGuard() { --ctx_.depth_; }
        DepthGuard(const DepthGuard&) = delete;
        DepthGuard& operator=(const DepthGuard&) = delete;

    private:
        TraversalContext& ctx_;
    };

    // Pushes addr onto the ancestor path for the remainder of this node's
    // visit, popping unconditionally on return (including via exception).
    class PathGuard {
    public:
        PathGuard(TraversalContext& ctx, Address addr) : ctx_(ctx), addr_(addr) { ctx_.onPath_.insert(addr_); }
        ~PathGuard() { ctx_.onPath_.erase(addr_); }
        PathGuard(const PathGuard&) = delete;
        PathGuard& operator=(const PathGuard&) = delete;

    private:
        TraversalContext& ctx_;
        Address addr_;
    };

private:
    const EngineConfig& config_;
    std::atomic<bool>* cancelFlag_;
    std::size_t depth_ = 0;
    std::unordered_set<Address> onPath_;
    std::unordered_map<Address, std::string> typeNameCache_;
};

} // namespace heap_lens
