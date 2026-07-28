#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "heap_lens/address.hpp"

namespace heap_lens {

// A concept rather than a virtual interface: read<T> is called once per
// field/entry, the hottest path in the engine, so this lets the compiler
// monomorphize and inline every read instead of paying for a vtable call.
// Checked against a representative sample of read<T> instantiations rather
// than every possible T.
template <typename T>
concept MemoryReadable = requires(T& t, Address addr, std::size_t n) {
    { t.template read<std::uint8_t>(addr) } -> std::same_as<std::optional<std::uint8_t>>;
    { t.template read<std::int32_t>(addr) } -> std::same_as<std::optional<std::int32_t>>;
    { t.template read<std::int64_t>(addr) } -> std::same_as<std::optional<std::int64_t>>;
    { t.template read<double>(addr) } -> std::same_as<std::optional<double>>;
    { t.readBytes(addr, n) } -> std::same_as<std::optional<std::vector<std::byte>>>;
};

} // namespace heap_lens
