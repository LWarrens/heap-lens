#pragma once

#include <optional>
#include <string>
#include <vector>

#include "heap_lens/object_model.hpp"
#include "heap_lens_fixtures/toy_transport.hpp"
#include "heap_lens_fixtures/toy_types.hpp"

namespace heap_lens_fixtures {

// A minimal ObjectModel for the toy struct layout above. This is the
// "reference plugin" the extraction seam calls for: a hand-built object
// graph driven through the *unmodified* engine to prove the core is truly
// model-agnostic.
class ToyObjectModel : public heap_lens::ObjectModel<InProcessTransport> {
public:
    explicit ToyObjectModel(InProcessTransport& io);

    std::optional<std::string> typeName(heap_lens::Address addr) override;
    bool isOpaque(const std::string& typeName) const override;
    heap_lens::ProbeResult<heap_lens::Value> decodePrimitive(heap_lens::Address addr,
                                                             const std::string& typeName) override;
    heap_lens::ProbeResult<heap_lens::Collection> decodeCollection(heap_lens::Address addr,
                                                                    const std::string& typeName) override;
    heap_lens::ProbeResult<std::vector<heap_lens::AttributeMember>> expandObject(
        heap_lens::Address addr, const std::string& typeName) override;

    // Type-name constants, exposed so tests/policies can refer to them by
    // name instead of duplicating string literals.
    static constexpr const char* kIntLeaf = "toy.IntLeaf";
    static constexpr const char* kStringLeaf = "toy.StringLeaf";
    static constexpr const char* kNode = "toy.Node";
    static constexpr const char* kListBox = "toy.ListBox";
    static constexpr const char* kOpaque = "toy.Opaque";

private:
    static std::string tagName(ToyTag tag);
};

// Free contract check, per the spec's "concept-based static_assert" guidance:
// a misused/mismatched model fails to compile with a clear message rather
// than surfacing as a runtime crash.
static_assert(heap_lens::ObjectModelLike<ToyObjectModel, InProcessTransport>,
              "ToyObjectModel must implement heap_lens::ObjectModel<InProcessTransport>");

} // namespace heap_lens_fixtures
