#include "heap_lens_fixtures/go_dynamic_object_model.hpp"

namespace heap_lens_fixtures {

using heap_lens::Address;
using heap_lens::AttributeMember;
using heap_lens::Collection;
using heap_lens::CollectionEntry;
using heap_lens::CollectionKind;
using heap_lens::ProbeResult;
using heap_lens::Value;

namespace {

// See go_dynamic_object_model.hpp's class doc comment for how these were
// derived and verified.
constexpr std::uintptr_t kEfaceTypeOffset = 0;
constexpr std::uintptr_t kEfaceDataOffset = 8;

constexpr std::uintptr_t kTypeKindOffset = 23;
constexpr std::uintptr_t kTypeCommonHeaderSize = 48;

constexpr std::uint8_t kKindInt64 = 6;
constexpr std::uint8_t kKindPointer = 22;
constexpr std::uint8_t kKindSlice = 23;
constexpr std::uint8_t kKindString = 24;
constexpr std::uint8_t kKindStruct = 25;

constexpr std::uintptr_t kPtrOrSliceElemOffset = kTypeCommonHeaderSize; // 48

constexpr std::uintptr_t kStructFieldsDataOffset = kTypeCommonHeaderSize + 8;  // 56
constexpr std::uintptr_t kStructFieldsLenOffset = kStructFieldsDataOffset + 8; // 64

constexpr std::uintptr_t kStructFieldSize = 24;
constexpr std::uintptr_t kStructFieldNameOffset = 0;
constexpr std::uintptr_t kStructFieldOffsetOffset = 16;

Address addOffset(Address base, std::uintptr_t offset) {
    return Address{static_cast<std::uintptr_t>(base) + offset};
}

} // namespace

GoDynamicObjectModel::GoDynamicObjectModel(LiveProcessTransport& io)
    : heap_lens::ObjectModel<LiveProcessTransport>(io) {}

std::optional<std::uint8_t> GoDynamicObjectModel::readKind(Address typeAddr) {
    return io_.read<std::uint8_t>(addOffset(typeAddr, kTypeKindOffset));
}

std::optional<std::string> GoDynamicObjectModel::typeName(Address addr) {
    auto typePtr = io_.read<std::uintptr_t>(addOffset(addr, kEfaceTypeOffset));
    if (!typePtr) {
        return std::nullopt; // the read itself failed -- torn/inaccessible memory
    }
    if (*typePtr == 0) {
        return kGoNil; // a legitimately nil interface{}, not a read failure
    }
    Address typeAddr{*typePtr};
    auto kind = readKind(typeAddr);
    if (!kind) {
        return std::nullopt;
    }
    switch (*kind) {
        case kKindInt64: return std::string(kGoInt);
        case kKindString: return std::string(kGoString);
        case kKindSlice: return std::string(kGoSlice);
        case kKindStruct: return std::string(kGoStruct);
        case kKindPointer: {
            auto elemPtr = io_.read<std::uintptr_t>(addOffset(typeAddr, kPtrOrSliceElemOffset));
            if (elemPtr && *elemPtr != 0) {
                auto elemKind = readKind(Address{*elemPtr});
                if (elemKind && *elemKind == kKindStruct) {
                    return std::string(kGoStruct); // resolveStructTarget() redoes this unwrap
                }
            }
            return std::string(kGoPtr);
        }
        default: return std::string("go.kind") + std::to_string(*kind);
    }
}

bool GoDynamicObjectModel::isOpaque(const std::string& typeName) const {
    return typeName == kGoPtr;
}

ProbeResult<Value> GoDynamicObjectModel::decodePrimitive(Address addr, const std::string& typeName) {
    if (typeName == kGoNil) {
        return ProbeResult<Value>::ok(Value::null());
    }
    if (typeName != kGoInt && typeName != kGoString) {
        return ProbeResult<Value>::notApplicable();
    }
    auto dataPtr = io_.read<std::uintptr_t>(addOffset(addr, kEfaceDataOffset));
    if (!dataPtr || *dataPtr == 0) {
        return ProbeResult<Value>::unreadable();
    }
    if (typeName == kGoInt) {
        auto value = io_.read<std::int64_t>(Address{*dataPtr});
        if (!value) {
            return ProbeResult<Value>::unreadable();
        }
        return ProbeResult<Value>::ok(Value::integer(*value));
    }
    // kGoString: Data points to a boxed Go string header { Data *byte; Len int }.
    auto strDataPtr = io_.read<std::uintptr_t>(Address{*dataPtr});
    auto strLen = io_.read<std::int64_t>(addOffset(Address{*dataPtr}, 8));
    if (!strDataPtr || !strLen || *strLen < 0) {
        return ProbeResult<Value>::unreadable();
    }
    auto bytes = io_.readBytes(Address{*strDataPtr}, static_cast<std::size_t>(*strLen));
    if (!bytes) {
        return ProbeResult<Value>::unreadable();
    }
    std::string text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    return ProbeResult<Value>::ok(Value::str(std::move(text)));
}

ProbeResult<Collection> GoDynamicObjectModel::decodeCollection(Address addr, const std::string& typeName) {
    if (typeName != kGoSlice) {
        return ProbeResult<Collection>::notApplicable();
    }
    auto typePtr = io_.read<std::uintptr_t>(addOffset(addr, kEfaceTypeOffset));
    auto dataPtr = io_.read<std::uintptr_t>(addOffset(addr, kEfaceDataOffset));
    if (!typePtr || !dataPtr || *dataPtr == 0) {
        return ProbeResult<Collection>::unreadable();
    }
    auto elemTypePtr = io_.read<std::uintptr_t>(addOffset(Address{*typePtr}, kPtrOrSliceElemOffset));
    if (!elemTypePtr || *elemTypePtr == 0) {
        return ProbeResult<Collection>::unreadable();
    }
    auto elemSize = io_.read<std::uintptr_t>(Address{*elemTypePtr}); // abi.Type.Size_ is the first field
    // Boxed Go slice header: { Data unsafe.Pointer; Len int; Cap int }.
    auto sliceDataPtr = io_.read<std::uintptr_t>(Address{*dataPtr});
    auto sliceLen = io_.read<std::int64_t>(addOffset(Address{*dataPtr}, 8));
    if (!elemSize || *elemSize == 0 || !sliceDataPtr || !sliceLen || *sliceLen < 0) {
        return ProbeResult<Collection>::unreadable();
    }
    Collection collection;
    collection.kind = CollectionKind::Sequence;
    for (std::int64_t i = 0; i < *sliceLen; ++i) {
        Address elemAddr = addOffset(Address{*sliceDataPtr}, static_cast<std::uintptr_t>(i) * (*elemSize));
        collection.entries.push_back(CollectionEntry{std::nullopt, elemAddr});
    }
    return ProbeResult<Collection>::ok(std::move(collection));
}

std::optional<GoDynamicObjectModel::ResolvedStruct> GoDynamicObjectModel::resolveStructTarget(Address efaceAddr) {
    auto typePtr = io_.read<std::uintptr_t>(addOffset(efaceAddr, kEfaceTypeOffset));
    auto dataPtr = io_.read<std::uintptr_t>(addOffset(efaceAddr, kEfaceDataOffset));
    if (!typePtr || *typePtr == 0 || !dataPtr || *dataPtr == 0) {
        return std::nullopt;
    }
    auto kind = readKind(Address{*typePtr});
    if (!kind) {
        return std::nullopt;
    }
    if (*kind == kKindPointer) {
        auto elemTypePtr = io_.read<std::uintptr_t>(addOffset(Address{*typePtr}, kPtrOrSliceElemOffset));
        if (!elemTypePtr || *elemTypePtr == 0) {
            return std::nullopt;
        }
        auto elemKind = readKind(Address{*elemTypePtr});
        if (!elemKind || *elemKind != kKindStruct) {
            return std::nullopt;
        }
        // Pointer is direct-iface: Data IS the pointee's address directly.
        return ResolvedStruct{Address{*dataPtr}, Address{*elemTypePtr}};
    }
    if (*kind == kKindStruct) {
        // Boxed by value: Data points to a heap copy of the struct.
        return ResolvedStruct{Address{*dataPtr}, Address{*typePtr}};
    }
    return std::nullopt;
}

ProbeResult<std::vector<AttributeMember>> GoDynamicObjectModel::expandObject(Address addr,
                                                                             const std::string& typeName) {
    if (typeName != kGoStruct) {
        return ProbeResult<std::vector<AttributeMember>>::notApplicable();
    }
    auto resolved = resolveStructTarget(addr);
    if (!resolved) {
        return ProbeResult<std::vector<AttributeMember>>::unreadable();
    }
    auto fieldsData = io_.read<std::uintptr_t>(addOffset(resolved->structTypeAddr, kStructFieldsDataOffset));
    auto fieldsLen = io_.read<std::int64_t>(addOffset(resolved->structTypeAddr, kStructFieldsLenOffset));
    if (!fieldsData || !fieldsLen || *fieldsLen < 0) {
        return ProbeResult<std::vector<AttributeMember>>::unreadable();
    }
    std::vector<AttributeMember> members;
    for (std::int64_t i = 0; i < *fieldsLen; ++i) {
        Address fieldEntry = addOffset(Address{*fieldsData}, static_cast<std::uintptr_t>(i) * kStructFieldSize);
        auto namePtr = io_.read<std::uintptr_t>(addOffset(fieldEntry, kStructFieldNameOffset));
        auto fieldOffset = io_.read<std::uintptr_t>(addOffset(fieldEntry, kStructFieldOffsetOffset));
        if (!namePtr || *namePtr == 0 || !fieldOffset) {
            continue;
        }
        // abi.Name encoding: byte0=flags, byte1=varint length (a single
        // byte suffices for these short field names), then that many raw
        // UTF-8 bytes -- see the header comment for how this was verified.
        auto lengthByte = io_.read<std::uint8_t>(addOffset(Address{*namePtr}, 1));
        if (!lengthByte) {
            continue;
        }
        auto nameBytes = io_.readBytes(addOffset(Address{*namePtr}, 2), *lengthByte);
        if (!nameBytes) {
            continue;
        }
        std::string fieldName(reinterpret_cast<const char*>(nameBytes->data()), nameBytes->size());
        members.push_back(AttributeMember{std::move(fieldName), addOffset(resolved->structAddr, *fieldOffset)});
    }
    return ProbeResult<std::vector<AttributeMember>>::ok(std::move(members));
}

} // namespace heap_lens_fixtures
