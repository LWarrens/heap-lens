#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "heap_lens/address.hpp"

namespace heap_lens_fixtures {

// A trivial in-process transport: the "foreign heap" is just this
// process's own memory, so a read is a memcpy from a reinterpreted
// pointer. A real transport plugin (live process, core dump, ...) is
// future work -- this fixture exists to prove the engine is
// transport-agnostic, not to implement a production transport.
//
// To exercise the engine's "every read is fallible" contract without
// actually dereferencing invalid memory (which would crash the test
// process), specific addresses can be marked "poisoned": reads against
// them return std::nullopt as if the read had torn or failed, exactly as
// the engine's Robustness section requires it to handle.
class InProcessTransport {
public:
    template <typename T>
    std::optional<T> read(heap_lens::Address addr) const {
        if (failsAt(addr, sizeof(T))) {
            return std::nullopt;
        }
        T value{};
        std::memcpy(&value, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(addr)), sizeof(T));
        return value;
    }

    std::optional<std::vector<std::byte>> readBytes(heap_lens::Address addr, std::size_t n) const {
        if (failsAt(addr, n)) {
            return std::nullopt;
        }
        std::vector<std::byte> buf(n);
        std::memcpy(buf.data(), reinterpret_cast<const void*>(static_cast<std::uintptr_t>(addr)), n);
        return buf;
    }

    // Fail *every* read at addr, as if the whole object read tore.
    void poison(heap_lens::Address addr) { poisoned_.insert(addr); }

    // Fail only reads of at least minSize bytes at addr, leaving smaller
    // reads intact. Lets a test make a container-header/length read fail
    // while the small type-identifying read at the same address still
    // succeeds -- the exact shape the engine's ContainerHeaderUnreadable
    // stop reason exists to describe.
    void poisonReadsAtLeast(heap_lens::Address addr, std::size_t minSize) { sizePoisoned_[addr] = minSize; }

private:
    bool failsAt(heap_lens::Address addr, std::size_t size) const {
        if (heap_lens::isNull(addr) || poisoned_.count(addr) != 0) {
            return true;
        }
        auto it = sizePoisoned_.find(addr);
        return it != sizePoisoned_.end() && size >= it->second;
    }

    std::unordered_set<heap_lens::Address> poisoned_;
    std::unordered_map<heap_lens::Address, std::size_t> sizePoisoned_;
};

// Converts a real in-process pointer to the toy fixture's object handle.
template <typename T>
heap_lens::Address addressOf(const T& obj) {
    return static_cast<heap_lens::Address>(reinterpret_cast<std::uintptr_t>(&obj));
}

inline heap_lens::Address addressOfPtr(const void* ptr) {
    return static_cast<heap_lens::Address>(reinterpret_cast<std::uintptr_t>(ptr));
}

} // namespace heap_lens_fixtures
