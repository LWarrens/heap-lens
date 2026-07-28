#include "heap_lens_fixtures/toy_object_model.hpp"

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

ToyObjectModel::ToyObjectModel(InProcessTransport& io) : heap_lens::ObjectModel<InProcessTransport>(io) {}

std::string ToyObjectModel::tagName(ToyTag tag) {
    switch (tag) {
        case ToyTag::IntLeaf: return kIntLeaf;
        case ToyTag::StringLeaf: return kStringLeaf;
        case ToyTag::Node: return kNode;
        case ToyTag::ListBox: return kListBox;
        case ToyTag::Opaque: return kOpaque;
    }
    return "toy.Unknown";
}

std::optional<std::string> ToyObjectModel::typeName(Address addr) {
    auto header = io_.read<ToyHeader>(addr);
    if (!header) {
        return std::nullopt;
    }
    return tagName(header->tag);
}

bool ToyObjectModel::isOpaque(const std::string& typeName) const {
    return typeName == kOpaque;
}

ProbeResult<Value> ToyObjectModel::decodePrimitive(Address addr, const std::string& typeName) {
    if (typeName == kIntLeaf) {
        auto leaf = io_.read<ToyIntLeaf>(addr);
        if (!leaf) {
            // A genuine IntLeaf whose read tore: Unreadable, not
            // NotApplicable -- so the engine degrades it to an Unreadable
            // reference instead of trying to expand it generically.
            return ProbeResult<Value>::unreadable();
        }
        return ProbeResult<Value>::ok(Value::integer(leaf->value));
    }
    if (typeName == kStringLeaf) {
        auto leaf = io_.read<ToyStringLeaf>(addr);
        if (!leaf) {
            return ProbeResult<Value>::unreadable();
        }
        // text[] is fixed-size and always zero-initialized by the
        // fixture's constructors, so it is safely nul-terminated.
        return ProbeResult<Value>::ok(Value::str(std::string(leaf->text)));
    }
    return ProbeResult<Value>::notApplicable();
}

ProbeResult<Collection> ToyObjectModel::decodeCollection(Address addr, const std::string& typeName) {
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
        collection.entries.push_back(CollectionEntry{std::nullopt, addressOfPtr(box->items[i])});
    }
    return ProbeResult<Collection>::ok(std::move(collection));
}

ProbeResult<std::vector<AttributeMember>> ToyObjectModel::expandObject(Address addr, const std::string& typeName) {
    if (typeName != kNode) {
        // Not a generically-expandable shape at all -> NotApplicable, which
        // the engine reports as StopReason::Unexpandable.
        return ProbeResult<std::vector<AttributeMember>>::notApplicable();
    }
    auto node = io_.read<ToyNode>(addr);
    if (!node) {
        // A genuine Node whose header read tore -> Unreadable.
        return ProbeResult<std::vector<AttributeMember>>::unreadable();
    }
    std::vector<AttributeMember> members;
    const Address leftAddr = addressOfPtr(node->left);
    const Address rightAddr = addressOfPtr(node->right);
    if (!heap_lens::isNull(leftAddr)) {
        members.push_back(AttributeMember{"left", leftAddr});
    }
    if (!heap_lens::isNull(rightAddr)) {
        members.push_back(AttributeMember{"right", rightAddr});
    }
    return ProbeResult<std::vector<AttributeMember>>::ok(std::move(members));
}

} // namespace heap_lens_fixtures
