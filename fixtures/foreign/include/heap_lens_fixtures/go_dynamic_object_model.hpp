#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "heap_lens/object_model.hpp"
#include "heap_lens_fixtures/live_process_transport.hpp"

namespace heap_lens_fixtures {

// A genuinely DYNAMIC ObjectModel: unlike ForeignToyObjectModel (which
// hand-rolls a tag-prefixed struct convention shared with its own target),
// this one hardcodes ZERO knowledge of the target's domain-specific types
// -- no field names, no struct offsets, nothing about the toy graph's
// shape at all. Everything it knows is Go's OWN runtime ABI: how
// interface{} (eface), abi.Type, abi.PtrType, abi.SliceType, and
// abi.StructType are laid out in memory -- the same self-describing
// metadata Go's own `reflect` package is built on. Field names, types,
// and offsets are discovered by walking that metadata at read time,
// exactly the way a real Go debugger would, not agreed on in advance.
//
// Every offset below was verified empirically against the installed Go
// 1.26.5 toolchain (windows/amd64) by cross-checking raw memory bytes
// against `reflect`'s own ground-truth values (Kind/Size/NumField/Offset)
// via a throwaway calibration program -- not assumed from memory of
// older Go internals, which have changed before (e.g. the Name encoding
// changed in Go 1.20) and are not a stable public ABI. Re-verify before
// trusting this against a different Go release.
//
// Layout (offsets in bytes, all little-endian amd64):
//   eface           : { Type *abi.Type @0; Data unsafe.Pointer @8 }        (16)
//   abi.Type (common): Size_ @0; ...; Kind_ @23 (uint8)                    (48 total)
//   abi.PtrType      : Type(48) then Elem *abi.Type @48
//   abi.SliceType    : Type(48) then Elem *abi.Type @48
//   abi.StructType   : Type(48) then PkgPath Name @48 (1 ptr) then
//                       Fields []StructField: Data@56, Len@64, Cap@72
//   abi.StructField  : Name *byte @0; Typ *abi.Type @8; Offset uintptr @16 (24)
//   abi.Name encoding: byte0=flags(bit0=exported); byte1=varint length
//                       (single byte suffices for short field names);
//                       following L bytes = raw UTF-8 name, unterminated.
//   Go string header : Data *byte @0; Len int @8                          (16)
//   Go slice header  : Data unsafe.Pointer @0; Len int @8; Cap int @16    (24)
//
// Kind_ values observed (abi.Kind): Int64=6, Pointer=22, Slice=23,
// String=24, Struct=25 (only the kinds this toy graph actually uses).
//
// Scope: a pointer is followed exactly one level (sufficient for this
// fixture's *Node-shaped graph); struct fields/slice elements must be
// statically typed `interface{}` in the target program, since only
// interface{}-boxed values are self-describing at an arbitrary address --
// see fixtures/foreign/target_go_dynamic/main.go's doc comment for why.
class GoDynamicObjectModel : public heap_lens::ObjectModel<LiveProcessTransport> {
public:
    explicit GoDynamicObjectModel(LiveProcessTransport& io);

    std::optional<std::string> typeName(heap_lens::Address addr) override;
    bool isOpaque(const std::string& typeName) const override;
    heap_lens::ProbeResult<heap_lens::Value> decodePrimitive(heap_lens::Address addr,
                                                             const std::string& typeName) override;
    heap_lens::ProbeResult<heap_lens::Collection> decodeCollection(heap_lens::Address addr,
                                                                    const std::string& typeName) override;
    heap_lens::ProbeResult<std::vector<heap_lens::AttributeMember>> expandObject(
        heap_lens::Address addr, const std::string& typeName) override;

    static constexpr const char* kGoNil = "go.nil";
    static constexpr const char* kGoInt = "go.int";
    static constexpr const char* kGoString = "go.string";
    static constexpr const char* kGoSlice = "go.slice";
    static constexpr const char* kGoStruct = "go.struct";
    // A pointer to something other than a struct: reference-only, matches
    // no decoder, and is reported opaque so the engine short-circuits it
    // cleanly instead of falling through every decoder to Unexpandable.
    static constexpr const char* kGoPtr = "go.ptr";

private:
    struct ResolvedStruct {
        heap_lens::Address structAddr;
        heap_lens::Address structTypeAddr;
    };
    // Resolves an eface's {Type,Data} into "the struct to actually
    // expand" -- following exactly one level of pointer indirection if
    // Kind==Pointer, otherwise treating Data as an already-boxed struct
    // copy (Kind==Struct). nullopt if the type isn't (or doesn't point
    // to) a struct, or a read failed.
    std::optional<ResolvedStruct> resolveStructTarget(heap_lens::Address efaceAddr);
    std::optional<std::uint8_t> readKind(heap_lens::Address typeAddr);
};

static_assert(heap_lens::ObjectModelLike<GoDynamicObjectModel, LiveProcessTransport>,
              "GoDynamicObjectModel must implement heap_lens::ObjectModel<LiveProcessTransport>");

} // namespace heap_lens_fixtures
