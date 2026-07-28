#pragma once

#include <cstdint>
#include <functional>

namespace heap_lens {

// An address in the foreign heap. Deliberately an `enum class` over the
// underlying integer rather than a bare integer type: addresses are not
// arithmetic quantities to the engine (you don't add two of them), so this
// buys a little type safety for free at zero runtime cost.
enum class Address : std::uintptr_t {};

inline constexpr Address kNullAddress = Address{0};

inline bool isNull(Address addr) {
    return addr == kNullAddress;
}

} // namespace heap_lens

namespace std {
template <>
struct hash<heap_lens::Address> {
    std::size_t operator()(heap_lens::Address addr) const noexcept {
        return std::hash<std::uintptr_t>{}(static_cast<std::uintptr_t>(addr));
    }
};
} // namespace std
