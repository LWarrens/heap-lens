#pragma once

#include <optional>
#include <string>
#include <vector>

#include "heap_lens/object_model.hpp"
#include "heap_lens_fixtures/live_process_transport.hpp"
#include "heap_lens_fixtures/toy_types.hpp"

namespace heap_lens_fixtures {

// The same tag-prefixed struct layout and dispatch logic as
// fixtures/toy's ToyObjectModel, but reading through a genuinely foreign
// LiveProcessTransport instead of an in-process memcpy. Proves the
// engine's ObjectModel/Transport split holds for a real cross-process
// read: the object model code is unchanged in shape, only the Transport
// type parameter differs.
class ForeignToyObjectModel : public heap_lens::ObjectModel<LiveProcessTransport> {
public:
    explicit ForeignToyObjectModel(LiveProcessTransport& io);

    std::optional<std::string> typeName(heap_lens::Address addr) override;
    bool isOpaque(const std::string& typeName) const override;
    heap_lens::ProbeResult<heap_lens::Value> decodePrimitive(heap_lens::Address addr,
                                                             const std::string& typeName) override;
    heap_lens::ProbeResult<heap_lens::Collection> decodeCollection(heap_lens::Address addr,
                                                                    const std::string& typeName) override;
    heap_lens::ProbeResult<std::vector<heap_lens::AttributeMember>> expandObject(
        heap_lens::Address addr, const std::string& typeName) override;

    static constexpr const char* kIntLeaf = "toy.IntLeaf";
    static constexpr const char* kStringLeaf = "toy.StringLeaf";
    static constexpr const char* kNode = "toy.Node";
    static constexpr const char* kListBox = "toy.ListBox";
    static constexpr const char* kOpaque = "toy.Opaque";

private:
    static std::string tagName(ToyTag tag);
};

static_assert(heap_lens::ObjectModelLike<ForeignToyObjectModel, LiveProcessTransport>,
              "ForeignToyObjectModel must implement heap_lens::ObjectModel<LiveProcessTransport>");

} // namespace heap_lens_fixtures
