#pragma once

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <list>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "heap_lens/address.hpp"
#include "heap_lens/concepts.hpp"

namespace heap_lens {

// Which of ARC's four lists a tracked address currently belongs to. T1/T2
// hold resident pages (with data); B1/B2 are "ghosts" -- addresses evicted
// from T1/T2 respectively, remembered (without data) purely to adapt `p_`,
// the target size of T1. Hoisted out of CachingTransport (rather than a
// nested type) so it can name the default NodeMap in the class template's
// own parameter list below.
struct CachingTransportNode {
    enum class Tag { T1, T2, B1, B2 };

    Tag tag;
    std::list<Address>::iterator it; // this address's iterator in its current list
    std::optional<std::vector<std::byte>> data; // present only for T1/T2
    std::uint64_t generation = 0;                // meaningful only when data is present
};

// The map interface `nodes_` needs: keyed lookup/insert/erase by Address.
// Deliberately not tied to std::unordered_map's reference-stability
// guarantee -- CachingTransport only ever holds a Node& until the next
// insert/erase, the stricter contract an open-addressing map like
// ankerl::unordered_dense::map offers -- so any conforming map is a legal
// substitution.
template <typename M>
concept NodeMapLike = requires(M& m, const M& cm, Address addr, CachingTransportNode node) {
    { m.find(addr) };
    { cm.find(addr) };
    { m.insert_or_assign(addr, std::move(node)) };
    { m.erase(addr) };
    { m.at(addr) } -> std::same_as<CachingTransportNode&>;
};

// A read-through, page-aligned caching decorator over any MemoryReadable
// Inner. Core-adjacent infrastructure, not a fixture: nothing in
// engine.hpp/object_model.hpp knows this header exists; a caller opts in
// by wrapping their own transport (`Engine<CachingTransport<MyTransport>>`).
//
// Non-negotiable design rule: a cached entry's validity is judged ONLY by
// an explicit generation counter the consumer advances via bumpGeneration()
// -- never a structural proxy like container size, which can miss an
// in-place mutation that resizes nothing and would then silently serve
// stale data forever. `Config::maxGenerationLag` defaults to 1 (a page
// survives one bump before its bytes refresh), a mild tolerance so a
// typical tick loop isn't re-fetching everything every generation; pass 0
// if even one generation of staleness is unacceptable.
//
// Caching is page-aligned: an unaligned N-byte read may touch more than one
// page, each cached/invalidated independently with its own generation
// stamp. A full `pageSize`-byte read is issued even for a request narrower
// than one page, so a read right at the edge of a mapped region can see a
// caching-induced failure a non-caching read wouldn't have hit -- a real
// tradeoff of page-granularity caching, not a bug.
//
// Eviction is ARC, not plain LRU: a heap walk streams through most pages
// exactly once while a small set of hot pages gets revisited every
// generation, and plain LRU lets one big scan evict everything
// recency-tracked, including pages hot by frequency rather than recency.
// ARC (see README references) tracks recency/frequency via two resident
// lists (T1/T2) and two address-only ghost lists (B1/B2) that steer the
// T1/T2 balance, self-tuning without a hand-picked ratio. Generation
// staleness is orthogonal to ARC residency: a resident-but-stale page is
// refreshed in place by fetchPage() and still counts as a hit.
//
// NodeMap (the container backing `nodes_`) defaults to std::unordered_map
// but is swappable for something more cache-friendly on this hot path --
// e.g. ankerl::unordered_dense::map<Address, CachingTransportNode>
// (https://github.com/martinus/unordered_dense) -- as the second template
// argument. This header doesn't include, vendor, or reference that
// dependency itself.
template <MemoryReadable Inner, NodeMapLike NodeMap = std::unordered_map<Address, CachingTransportNode>>
class CachingTransport {
public:
    struct Config {
        std::size_t pageSize = 4096;       // must be a power of two
        std::size_t maxCachedPages = 4096; // ARC budget `c`: max resident (T1+T2) pages
        std::uint64_t maxGenerationLag = 1; // 0 = valid only at the exact current generation
    };

    struct Stats {
        std::uint64_t hits = 0;
        std::uint64_t misses = 0;
    };

    explicit CachingTransport(Inner& inner, Config config = {}) : inner_(inner), config_(config) {
        assert(config_.pageSize > 0 && (config_.pageSize & (config_.pageSize - 1)) == 0 &&
               "CachingTransport::Config::pageSize must be a power of two");
    }

    template <typename T>
    std::optional<T> read(Address addr) const {
        auto bytes = readBytes(addr, sizeof(T));
        if (!bytes) {
            return std::nullopt;
        }
        T value{};
        std::memcpy(&value, bytes->data(), sizeof(T));
        return value;
    }

    std::optional<std::vector<std::byte>> readBytes(Address addr, std::size_t n) const {
        if (n == 0) {
            return std::vector<std::byte>{};
        }
        const auto start = static_cast<std::uintptr_t>(addr);
        const auto end = start + n;
        const std::uintptr_t pageMask = ~(static_cast<std::uintptr_t>(config_.pageSize) - 1);

        std::vector<std::byte> result;
        result.reserve(n);
        std::uintptr_t cur = start;
        while (cur < end) {
            const std::uintptr_t pageBase = cur & pageMask;
            const std::byte* page = fetchPage(Address{pageBase});
            if (page == nullptr) {
                return std::nullopt;
            }
            const std::size_t offsetInPage = static_cast<std::size_t>(cur - pageBase);
            const std::size_t avail = config_.pageSize - offsetInPage;
            const std::size_t need = static_cast<std::size_t>(end - cur);
            const std::size_t take = (std::min)(avail, need);
            result.insert(result.end(), page + offsetInPage, page + offsetInPage + take);
            cur += take;
        }
        return result;
    }

    // Advances the generation counter. Every entry cached before this call
    // is now judged against the NEW current generation -- immediately
    // stale (and re-fetched on next access) unless maxGenerationLag
    // tolerates the gap. This is the ONLY invalidation signal this module
    // recognizes; see the class-level design-principle note.
    void bumpGeneration() noexcept { ++currentGeneration_; }

    // Drops every cached entry unconditionally, regardless of generation --
    // distinct from bumpGeneration(), which only marks entries stale. Use
    // this for "the underlying memory layout changed entirely" (reattaching
    // to a different target, address space reshaped), not routine per-pass
    // invalidation. Doesn't reset stats() or the generation counter, but
    // does reset ARC's adaptive T1/T2 target (`p`) to 0 -- a fresh target
    // for a now-irrelevant tuning decision.
    void clear() noexcept {
        nodes_.clear();
        t1_.clear();
        t2_.clear();
        b1_.clear();
        b2_.clear();
        p_ = 0;
    }

    [[nodiscard]] Stats stats() const noexcept { return stats_; }

private:
    using Node = CachingTransportNode;
    using Tag = CachingTransportNode::Tag;

    // A Node& from nodes_ is never held across a nodes_.erase/insert_or_assign
    // call -- an open-addressing NodeMap wouldn't guarantee it stays valid,
    // unlike std::unordered_map. Preserve that discipline; it's what keeps
    // NodeMap a true drop-in swap.

    bool generationValid(std::uint64_t entryGeneration) const noexcept {
        // currentGeneration_ only ever increases (bumpGeneration), so this
        // subtraction never underflows.
        return (currentGeneration_ - entryGeneration) <= config_.maxGenerationLag;
    }

    // ARC's REPLACE(x, p) procedure: evict exactly one resident page,
    // demoting it into the matching ghost list (data dropped, address
    // remembered). `requesterInB2` is whether the access that triggered
    // this replacement was itself a B2 ghost hit -- part of the paper's
    // tie-breaking rule between shrinking T1 vs T2.
    void evictOneForReplace(bool requesterInB2) const {
        if (!t1_.empty() && ((requesterInB2 && t1_.size() == p_) || t1_.size() > p_)) {
            const Address victim = t1_.back();
            t1_.pop_back();
            Node& vnode = nodes_.at(victim);
            vnode.data.reset();
            vnode.tag = Tag::B1;
            b1_.push_front(victim);
            vnode.it = b1_.begin();
        } else if (!t2_.empty()) {
            const Address victim = t2_.back();
            t2_.pop_back();
            Node& vnode = nodes_.at(victim);
            vnode.data.reset();
            vnode.tag = Tag::B2;
            b2_.push_front(victim);
            vnode.it = b2_.begin();
        }
    }

    // |T1| == c, B1 empty by invariant: the LRU page of T1 is evicted
    // outright, with no ghost entry (there's no room to remember it).
    void evictT1LRUNoGhost() const {
        const Address victim = t1_.back();
        t1_.pop_back();
        nodes_.erase(victim);
    }

    // Drops the LRU entry of a ghost list entirely (list + map), making
    // room within the 2c ghost-list bound.
    void eraseGhostLRU(std::list<Address>& ghost) const {
        if (ghost.empty()) {
            return;
        }
        const Address victim = ghost.back();
        ghost.pop_back();
        nodes_.erase(victim);
    }

    // A hit in T1 or T2 always promotes to the MRU end of T2: a second
    // touch is exactly ARC's definition of "this page is frequency-hot,
    // not just recency-hot."
    void promoteToT2(Address addr, Node& node) const {
        if (node.tag == Tag::T1) {
            t1_.erase(node.it);
        } else {
            t2_.erase(node.it);
        }
        t2_.push_front(addr);
        node.tag = Tag::T2;
        node.it = t2_.begin();
    }

    void placeInT1(Address addr, std::vector<std::byte> data) const {
        t1_.push_front(addr);
        Node node;
        node.tag = Tag::T1;
        node.it = t1_.begin();
        node.data = std::move(data);
        node.generation = currentGeneration_;
        nodes_.insert_or_assign(addr, std::move(node));
    }

    // A B1/B2 ghost hit lands directly in T2 (not T1): being revisited
    // after having already been evicted once is itself a frequency signal.
    // `node` must already have been removed from its ghost list by the
    // caller; this reuses the same map slot.
    void placeInT2FromGhost(Address addr, Node& node, std::vector<std::byte> data) const {
        t2_.push_front(addr);
        node.tag = Tag::T2;
        node.it = t2_.begin();
        node.data = std::move(data);
        node.generation = currentGeneration_;
    }

    // Returns a pointer to a `pageSize`-byte buffer for the page containing
    // `pageAddr` (which must already be page-aligned), fetching through
    // Inner and updating the cache/ARC state/stats as needed. nullptr if
    // Inner's read failed.
    const std::byte* fetchPage(Address pageAddr) const {
        auto it = nodes_.find(pageAddr);

        // Resident (T1 or T2): an ARC cache hit regardless of freshness --
        // generation staleness only decides whether bytes need refreshing.
        if (it != nodes_.end() && (it->second.tag == Tag::T1 || it->second.tag == Tag::T2)) {
            Node& node = it->second;
            if (generationValid(node.generation)) {
                ++stats_.hits;
            } else {
                ++stats_.misses;
                auto fetched = inner_.readBytes(pageAddr, config_.pageSize);
                if (!fetched) {
                    // Do not disturb the existing (stale) entry on a failed
                    // refetch -- a transient read failure shouldn't evict
                    // data that might still be requested successfully next
                    // time through a fresh fetchPage() call.
                    return nullptr;
                }
                node.data = std::move(*fetched);
                node.generation = currentGeneration_;
            }
            promoteToT2(pageAddr, node);
            return node.data->data();
        }

        // Not resident with data: a ghost hit (B1/B2) or a total miss.
        // Either way a fresh read from Inner is required before any list
        // bookkeeping happens.
        ++stats_.misses;
        auto fetched = inner_.readBytes(pageAddr, config_.pageSize);
        if (!fetched) {
            return nullptr;
        }

        const bool ghostB1 = it != nodes_.end() && it->second.tag == Tag::B1;
        const bool ghostB2 = it != nodes_.end() && it->second.tag == Tag::B2;
        const std::size_t c = config_.maxCachedPages;

        if (ghostB1) {
            // Adapt p upward: a B1 hit means T1 is shrinking pages that
            // turn out to still matter.
            const std::size_t delta = (std::max)(b2_.size() / (std::max)(b1_.size(), std::size_t{1}), std::size_t{1});
            p_ = (std::min)(c, p_ + delta);
            evictOneForReplace(/*requesterInB2=*/false);
            b1_.erase(it->second.it);
            placeInT2FromGhost(pageAddr, it->second, std::move(*fetched));
        } else if (ghostB2) {
            // Adapt p downward: symmetric case for T2.
            const std::size_t delta = (std::max)(b1_.size() / (std::max)(b2_.size(), std::size_t{1}), std::size_t{1});
            p_ = delta > p_ ? std::size_t{0} : p_ - delta;
            evictOneForReplace(/*requesterInB2=*/true);
            b2_.erase(it->second.it);
            placeInT2FromGhost(pageAddr, it->second, std::move(*fetched));
        } else {
            // Total miss: pageAddr is in none of T1/T2/B1/B2.
            const std::size_t t1b1 = t1_.size() + b1_.size();
            if (t1b1 == c) {
                if (t1_.size() < c) {
                    eraseGhostLRU(b1_);
                    evictOneForReplace(false);
                } else {
                    evictT1LRUNoGhost();
                }
            } else if (t1b1 < c && (t1b1 + t2_.size() + b2_.size()) >= c) {
                if (t1b1 + t2_.size() + b2_.size() == 2 * c) {
                    eraseGhostLRU(b2_);
                }
                evictOneForReplace(false);
            }
            placeInT1(pageAddr, std::move(*fetched));
        }

        return nodes_.at(pageAddr).data->data();
    }

    Inner& inner_;
    Config config_;
    mutable NodeMap nodes_;
    mutable std::list<Address> t1_; // recency list: resident, seen once recently
    mutable std::list<Address> t2_; // frequency list: resident, seen >=2 times recently
    mutable std::list<Address> b1_; // ghost of t1: address only, no data
    mutable std::list<Address> b2_; // ghost of t2: address only, no data
    mutable std::size_t p_ = 0;     // adaptive target size for t1_
    mutable std::uint64_t currentGeneration_ = 0;
    mutable Stats stats_{};
};

// A CachingTransport<Inner> is itself MemoryReadable (so
// Engine<CachingTransport<Inner>> compiles unmodified) for any Inner that
// is itself MemoryReadable, and additionally exposes the generation-control
// surface a caller needs to actually use the cache correctly.
template <typename T, typename Inner>
concept CachingTransportLike = MemoryReadable<Inner> && MemoryReadable<T> && requires(T& t) {
    { t.bumpGeneration() } noexcept;
    { t.clear() } noexcept;
};

} // namespace heap_lens
