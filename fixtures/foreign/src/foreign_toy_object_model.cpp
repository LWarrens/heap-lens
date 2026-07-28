#include "heap_lens_fixtures/foreign_toy_object_model.hpp"

#include <algorithm>
#include <cstdint>

namespace heap_lens_fixtures {

using heap_lens::Address;
using heap_lens::AttributeMember;
using heap_lens::Collection;
using heap_lens::CollectionEntry;
using heap_lens::CollectionKind;
using heap_lens::ProbeResult;
using heap_lens::Value;

namespace {
// The remote process's void* pointer values are copied verbatim into local
// ToyNode/ToyListBox structs by the read<T>() memcpy below; treating the
// bit pattern as an Address (never dereferencing it locally) is exactly
// how fixtures/toy's addressOfPtr is used, just inlined here to avoid
// pulling in toy_transport.hpp's unrelated InProcessTransport.
Address addressOfRemotePtr(const void* ptr) {
    return static_cast<Address>(reinterpret_cast<std::uintptr_t>(ptr));
}
} // namespace

ForeignToyObjectModel::ForeignToyObjectModel(LiveProcessTransport& io)
    : heap_lens::ObjectModel<LiveProcessTransport>(io) {}

std::string ForeignToyObjectModel::tagName(ToyTag tag) {
    switch (tag) {
        case ToyTag::IntLeaf: return kIntLeaf;
        case ToyTag::StringLeaf: return kStringLeaf;
        case ToyTag::Node: return kNode;
        case ToyTag::ListBox: return kListBox;
        case ToyTag::Opaque: return kOpaque;
    }
    return "toy.Unknown";
}

std::optional<std::string> ForeignToyObjectModel::typeName(Address addr) {
    auto header = io_.read<ToyHeader>(addr);
    if (!header) {
        return std::nullopt;
    }
    return tagName(header->tag);
}

bool ForeignToyObjectModel::isOpaque(const std::string& typeName) const {
    return typeName == kOpaque;
}

ProbeResult<Value> ForeignToyObjectModel::decodePrimitive(Address addr, const std::string& typeName) {
    if (typeName == kIntLeaf) {
        auto leaf = io_.read<ToyIntLeaf>(addr);
        if (!leaf) {
            return ProbeResult<Value>::unreadable();
        }
        return ProbeResult<Value>::ok(Value::integer(leaf->value));
    }
    if (typeName == kStringLeaf) {
        auto leaf = io_.read<ToyStringLeaf>(addr);
        if (!leaf) {
            return ProbeResult<Value>::unreadable();
        }
        return ProbeResult<Value>::ok(Value::str(std::string(leaf->text)));
    }
    return ProbeResult<Value>::notApplicable();
}

ProbeResult<Collection> ForeignToyObjectModel::decodeCollection(Address addr, const std::string& typeName) {
    if (typeName != kListBox) {
        return ProbeResult<Collection>::notApplicable();
    }
    auto box = io_.read<ToyListBox>(addr);
    if (!box) {
        return ProbeResult<Collection>::unreadable();
    }
    Collection collection;
    collection.kind = CollectionKind::Sequence;
    const std::size_t count = std::min<std::size_t>(box->count, kToyListBoxCapacity);
    for (std::size_t i = 0; i < count; ++i) {
        collection.entries.push_back(CollectionEntry{std::nullopt, addressOfRemotePtr(box->items[i])});
    }
    return ProbeResult<Collection>::ok(std::move(collection));
}

ProbeResult<std::vector<AttributeMember>> ForeignToyObjectModel::expandObject(Address addr,
                                                                              const std::string& typeName) {
    if (typeName != kNode) {
        return ProbeResult<std::vector<AttributeMember>>::notApplicable();
    }
    auto node = io_.read<ToyNode>(addr);
    if (!node) {
        return ProbeResult<std::vector<AttributeMember>>::unreadable();
    }
    std::vector<AttributeMember> members;
    const Address leftAddr = addressOfRemotePtr(node->left);
    const Address rightAddr = addressOfRemotePtr(node->right);
    if (!heap_lens::isNull(leftAddr)) {
        members.push_back(AttributeMember{"left", leftAddr});
    }
    if (!heap_lens::isNull(rightAddr)) {
        members.push_back(AttributeMember{"right", rightAddr});
    }
    return ProbeResult<std::vector<AttributeMember>>::ok(std::move(members));
}

} // namespace heap_lens_fixtures
