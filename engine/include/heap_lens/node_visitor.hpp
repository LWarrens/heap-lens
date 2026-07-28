#pragma once

#include "heap_lens/address.hpp"
#include "heap_lens/value.hpp"

namespace heap_lens {

// A transport-agnostic recursion callback handed to policy hooks (the
// custom type handler and the post-expand enrichment hook) so they can
// pull a child through the *same* pipeline -- cycle detection, depth
// budgeting, sentinels and all -- without depending on the engine's
// Transport template parameter. The engine implements this internally;
// policy authors only ever consume it.
class NodeVisitor {
public:
    virtual ~NodeVisitor() = default;
    virtual Value visit(Address addr) = 0;
};

} // namespace heap_lens
