#pragma once

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "heap_lens/address.hpp"

namespace heap_lens {

// Why the walk stopped at an unexpanded reference. An object we identified
// but chose not to open is information, not absence -- and *why* we declined
// is itself information a consumer can act on (a UI "expand further"
// affordance, a diff that ignores read failures, an agent deciding whether a
// deeper re-scan would help). Collapsing every non-expansion into one
// undifferentiated reference, as an earlier revision did, threw that away.
enum class StopReason {
    // A deny-listed reference-only type (function, module, type object,
    // frame, weakref, ...): never recursed into by design.
    Opaque,
    // A whole type the caller's policy elected to skip (shouldIgnoreType).
    IgnoredType,
    // A read failed (torn/partial/invalid) while identifying, decoding a
    // primitive, or expanding the object -- non-fatal, degraded here.
    Unreadable,
    // The object was identified and readable but is not a shape this model
    // knows how to open generically (no attribute table, etc.).
    Unexpandable,
    // A collection whose element storage looked present but whose header or
    // length field could not be read -- distinct from a plain Unreadable so
    // a consumer can tell "container we couldn't size" from "field we
    // couldn't read."
    ContainerHeaderUnreadable,
};

// A generic tagged-union output value: the engine's decoded/labeled
// projection of a single node reached while walking the foreign heap.
// Domain-neutral -- no ObjectModel, transport, or policy type appears here.
// Cycle, DepthLimit, and UnexpandedReference are sentinel-labeled markers:
// every place the walk stops early produces one of these instead of
// silently omitting the node.
class Value {
public:
    // Member/MapEntry hold a Value *by value*, making them self-referential
    // through their enclosing class, so they're forward-declared here and
    // defined below once Value is complete (std::vector of an
    // incomplete type is fine up until its members are actually used).
    struct Member;
    struct MapEntry;

    // An object we identified but chose not to open: opaque type, a
    // caller-ignored type, an unexpandable object, or a container whose
    // header couldn't be read. `reason` records which of those it was.
    struct Reference {
        Address address;
        std::string typeName;
        StopReason reason;
    };

    // Marks that a Sequence/Mapping exceeded the per-scan entry budget:
    // `omittedCount` entries past the limit were not materialized. Appended
    // as the final element (or, for a map, the key of a final entry) so the
    // truncation is itself a node in the tree, never a silent slice.
    struct CollectionTruncated {
        std::size_t omittedCount;
    };

    // A back-edge to a node already on the current root->node path.
    struct Cycle {
        Address address;
        std::string typeName;
    };

    // The (possibly per-type) depth budget was reached at this node.
    struct DepthLimit {
        Address address;
        std::string typeName;
    };

    enum class Kind {
        Null,
        Bool,
        Int,
        Float,
        String,
        Bytes,
        List,
        Map,
        Object,
        UnexpandedReference,
        Cycle,
        DepthLimit,
        CollectionTruncated,
    };

    Value();

    static Value null();
    static Value boolean(bool value);
    static Value integer(std::int64_t value);
    static Value real(double value);
    static Value str(std::string value);
    static Value bytes(std::vector<std::byte> value);
    static Value list(std::vector<Value> items);
    static Value map(std::vector<MapEntry> entries);
    static Value object(std::vector<Member> members);
    static Value unexpandedReference(Address address, std::string typeName, StopReason reason);
    static Value cycle(Address address, std::string typeName);
    static Value depthLimit(Address address, std::string typeName);
    static Value collectionTruncated(std::size_t omittedCount);

    Kind kind() const;

    bool asBool() const;
    std::int64_t asInt() const;
    double asReal() const;
    const std::string& asString() const;
    const std::vector<std::byte>& asBytes() const;
    const std::vector<Value>& asList() const;
    const std::vector<MapEntry>& asMap() const;
    const std::vector<Member>& asObject() const;
    const Reference& asUnexpandedReference() const;
    const Cycle& asCycle() const;
    const DepthLimit& asDepthLimit() const;
    const CollectionTruncated& asCollectionTruncated() const;

    // toJson() materializes a string; writeJson() streams directly into an
    // ostream so a large tree need not be buffered whole.
    void writeJson(std::ostream& out) const;
    std::string toJson() const;

private:
    using Storage = std::variant<
        std::monostate, // Null
        bool,
        std::int64_t,
        double,
        std::string,
        std::vector<std::byte>,
        std::vector<Value>,
        std::vector<MapEntry>,
        std::vector<Member>,
        Reference,
        Cycle,
        DepthLimit,
        CollectionTruncated>;

    explicit Value(Storage storage);

    Storage storage_;
};

// Out-of-line definitions of the nested types forward-declared above, now
// that Value is a complete type.
struct Value::Member {
    std::string name;
    Value value;
};

struct Value::MapEntry {
    Value key;
    Value value;
};

// Value has no template parameter, unlike the rest of the public surface,
// but stays header-only anyway for "just #include and go" adoption. The
// `inline` on every out-of-line definition below is load-bearing: without
// it, two TUs that both include this header would violate ODR when linked
// together. The free helper functions don't need `inline` -- the anonymous
// namespace already gives them internal linkage.
namespace {

void writeAddressHex(std::ostream& out, Address addr) {
    // Fixed-form "0x..." hex without perturbing the caller's stream flags
    // (an ostream is shared across a whole tree serialization, so mutating
    // its base/fill state mid-walk would be a lurking bug).
    char buf[2 + sizeof(std::uintptr_t) * 2 + 1];
    int n = std::snprintf(buf, sizeof(buf), "0x%llx",
                          static_cast<unsigned long long>(static_cast<std::uintptr_t>(addr)));
    if (n > 0) {
        out.write(buf, n);
    }
}

void writeBytesHex(std::ostream& out, const std::vector<std::byte>& bytes) {
    static const char kHex[] = "0123456789abcdef";
    for (std::byte b : bytes) {
        auto v = static_cast<unsigned>(b);
        out.put(kHex[(v >> 4) & 0xF]);
        out.put(kHex[v & 0xF]);
    }
}

void writeJsonEscapedString(std::ostream& out, const std::string& s) {
    out.put('"');
    for (char c : s) {
        switch (c) {
            case '"': out << "\\\""; break;
            case '\\': out << "\\\\"; break;
            case '\n': out << "\\n"; break;
            case '\r': out << "\\r"; break;
            case '\t': out << "\\t"; break;
            default:
                // Escape C0 control characters as \uXXXX; everything else --
                // including the individual continuation bytes of a multi-byte
                // UTF-8 sequence, which are all >= 0x80 -- passes through
                // verbatim, so valid UTF-8 in equals valid UTF-8 out.
                if (static_cast<unsigned char>(c) < 0x20) {
                    char esc[7];
                    std::snprintf(esc, sizeof(esc), "\\u%04x",
                                  static_cast<unsigned>(static_cast<unsigned char>(c)));
                    out << esc;
                } else {
                    out.put(c);
                }
        }
    }
    out.put('"');
}

// Round-trippable JSON number for a double. Default stream formatting prints
// 1.0 as "1" and silently drops precision; std::to_chars gives the shortest
// decimal that round-trips back to the exact same double. A ".0" is appended
// when the shortest form is bare-integral so the value still reads as a JSON
// number (and stays visibly a float). Non-finite doubles have no JSON
// spelling, so they degrade to null rather than emitting invalid JSON.
void writeJsonDouble(std::ostream& out, double value) {
    if (!std::isfinite(value)) {
        out << "null";
        return;
    }
    std::array<char, 32> buf{};
    auto [ptr, ec] = std::to_chars(buf.data(), buf.data() + buf.size(), value);
    if (ec != std::errc{}) {
        out << "null";
        return;
    }
    std::string_view text(buf.data(), static_cast<std::size_t>(ptr - buf.data()));
    out << text;
    if (text.find_first_of(".eEnN") == std::string_view::npos) {
        // No fractional part, exponent, or inf/nan marker -> append ".0".
        out << ".0";
    }
}

const char* stopReasonLabel(StopReason reason) {
    switch (reason) {
        case StopReason::Opaque: return "opaque";
        case StopReason::IgnoredType: return "ignoredType";
        case StopReason::Unreadable: return "unreadable";
        case StopReason::Unexpandable: return "unexpandable";
        case StopReason::ContainerHeaderUnreadable: return "containerHeaderUnreadable";
    }
    return "unknown";
}

void writeSentinelJson(std::ostream& out, const char* label, Address addr, const std::string& typeName) {
    out << "{\"" << label << "\":true,\"address\":";
    std::ostringstream hex;
    writeAddressHex(hex, addr);
    writeJsonEscapedString(out, hex.str());
    out << ",\"type\":";
    writeJsonEscapedString(out, typeName);
    out << "}";
}

} // namespace

inline Value::Value() : storage_(std::monostate{}) {}

inline Value::Value(Storage storage) : storage_(std::move(storage)) {}

inline Value Value::null() { return Value(Storage{std::monostate{}}); }
inline Value Value::boolean(bool value) { return Value(Storage{value}); }
inline Value Value::integer(std::int64_t value) { return Value(Storage{value}); }
inline Value Value::real(double value) { return Value(Storage{value}); }
inline Value Value::str(std::string value) { return Value(Storage{std::move(value)}); }
inline Value Value::bytes(std::vector<std::byte> value) { return Value(Storage{std::move(value)}); }
inline Value Value::list(std::vector<Value> items) { return Value(Storage{std::move(items)}); }
inline Value Value::map(std::vector<MapEntry> entries) { return Value(Storage{std::move(entries)}); }
inline Value Value::object(std::vector<Member> members) { return Value(Storage{std::move(members)}); }

inline Value Value::unexpandedReference(Address address, std::string typeName, StopReason reason) {
    return Value(Storage{Reference{address, std::move(typeName), reason}});
}

inline Value Value::cycle(Address address, std::string typeName) {
    return Value(Storage{Cycle{address, std::move(typeName)}});
}

inline Value Value::depthLimit(Address address, std::string typeName) {
    return Value(Storage{DepthLimit{address, std::move(typeName)}});
}

inline Value Value::collectionTruncated(std::size_t omittedCount) {
    return Value(Storage{CollectionTruncated{omittedCount}});
}

inline Value::Kind Value::kind() const {
    return static_cast<Kind>(storage_.index());
}

inline bool Value::asBool() const { return std::get<bool>(storage_); }
inline std::int64_t Value::asInt() const { return std::get<std::int64_t>(storage_); }
inline double Value::asReal() const { return std::get<double>(storage_); }
inline const std::string& Value::asString() const { return std::get<std::string>(storage_); }
inline const std::vector<std::byte>& Value::asBytes() const { return std::get<std::vector<std::byte>>(storage_); }
inline const std::vector<Value>& Value::asList() const { return std::get<std::vector<Value>>(storage_); }
inline const std::vector<Value::MapEntry>& Value::asMap() const { return std::get<std::vector<MapEntry>>(storage_); }
inline const std::vector<Value::Member>& Value::asObject() const { return std::get<std::vector<Member>>(storage_); }
inline const Value::Reference& Value::asUnexpandedReference() const { return std::get<Reference>(storage_); }
inline const Value::Cycle& Value::asCycle() const { return std::get<Cycle>(storage_); }
inline const Value::DepthLimit& Value::asDepthLimit() const { return std::get<DepthLimit>(storage_); }
inline const Value::CollectionTruncated& Value::asCollectionTruncated() const {
    return std::get<CollectionTruncated>(storage_);
}

inline void Value::writeJson(std::ostream& out) const {
    switch (kind()) {
        case Kind::Null:
            out << "null";
            break;
        case Kind::Bool:
            out << (asBool() ? "true" : "false");
            break;
        case Kind::Int:
            out << asInt();
            break;
        case Kind::Float:
            writeJsonDouble(out, asReal());
            break;
        case Kind::String:
            writeJsonEscapedString(out, asString());
            break;
        case Kind::Bytes: {
            out.put('"');
            out << "0x";
            writeBytesHex(out, asBytes());
            out.put('"');
            break;
        }
        case Kind::List: {
            out.put('[');
            bool first = true;
            for (const auto& item : asList()) {
                if (!first) out.put(',');
                first = false;
                item.writeJson(out);
            }
            out.put(']');
            break;
        }
        case Kind::Map: {
            out.put('[');
            bool first = true;
            for (const auto& entry : asMap()) {
                if (!first) out.put(',');
                first = false;
                out << "{\"key\":";
                entry.key.writeJson(out);
                out << ",\"value\":";
                entry.value.writeJson(out);
                out.put('}');
            }
            out.put(']');
            break;
        }
        case Kind::Object: {
            out.put('{');
            bool first = true;
            for (const auto& member : asObject()) {
                if (!first) out.put(',');
                first = false;
                writeJsonEscapedString(out, member.name);
                out.put(':');
                member.value.writeJson(out);
            }
            out.put('}');
            break;
        }
        case Kind::UnexpandedReference: {
            const auto& ref = asUnexpandedReference();
            out << "{\"$ref\":true,\"address\":";
            std::ostringstream hex;
            writeAddressHex(hex, ref.address);
            writeJsonEscapedString(out, hex.str());
            out << ",\"type\":";
            writeJsonEscapedString(out, ref.typeName);
            out << ",\"reason\":\"" << stopReasonLabel(ref.reason) << "\"}";
            break;
        }
        case Kind::Cycle: {
            const auto& c = asCycle();
            writeSentinelJson(out, "$cycle", c.address, c.typeName);
            break;
        }
        case Kind::DepthLimit: {
            const auto& d = asDepthLimit();
            writeSentinelJson(out, "$depthLimit", d.address, d.typeName);
            break;
        }
        case Kind::CollectionTruncated: {
            out << "{\"$truncated\":true,\"omittedCount\":" << asCollectionTruncated().omittedCount << "}";
            break;
        }
    }
}

inline std::string Value::toJson() const {
    std::ostringstream out;
    writeJson(out);
    return out.str();
}

} // namespace heap_lens
