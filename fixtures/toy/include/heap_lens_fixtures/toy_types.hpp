#pragma once

#include <cstddef>
#include <cstdint>

namespace heap_lens_fixtures {

// A hand-built "foreign heap" of plain, tag-prefixed C structs -- no
// vtables, no inheritance -- standing in for a scripting VM's typed
// objects. Every struct starts with a ToyTag so an ObjectModel can identify
// the object from nothing but its address, mirroring the general shape a
// real object model needs (a type identifier at a fixed offset) without
// adopting any specific runtime's actual layout. This layout is original to
// this fixture.
enum class ToyTag : std::uint32_t {
    IntLeaf,
    StringLeaf,
    Node,    // generic object with two named pointer members: left, right
    ListBox, // sequence collection of pointers
    Opaque,  // reference-only type; must never be recursed into
};

struct ToyHeader {
    ToyTag tag;
};

struct ToyIntLeaf {
    ToyTag tag = ToyTag::IntLeaf;
    std::int64_t value = 0;
};

inline constexpr std::size_t kToyStringCapacity = 64;

struct ToyStringLeaf {
    ToyTag tag = ToyTag::StringLeaf;
    char text[kToyStringCapacity] = {};
};

struct ToyNode {
    ToyTag tag = ToyTag::Node;
    void* left = nullptr;
    void* right = nullptr;
};

inline constexpr std::size_t kToyListBoxCapacity = 8;

struct ToyListBox {
    ToyTag tag = ToyTag::ListBox;
    std::uint32_t count = 0;
    void* items[kToyListBoxCapacity] = {};
};

struct ToyOpaque {
    ToyTag tag = ToyTag::Opaque;
    std::uint64_t internalHandle = 0;
};

} // namespace heap_lens_fixtures
