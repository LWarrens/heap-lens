#pragma once

#include <Python.h>

#include <optional>
#include <string>
#include <vector>

#include "heap_lens/object_model.hpp"
#include "heap_lens_fixtures/toy_transport.hpp"

namespace heap_lens_fixtures {

// An in-process ObjectModel decoding a *real* CPython 3.13 interpreter's
// object graph via the interpreter's own stable, public C API -- not raw
// struct offsets. There's no foreign process to read across here (the
// fixture *is* the interpreter), so decoding through
// Py_TYPE/PyLong_AsLongLong/etc. is strictly simpler and more robust than
// reimplementing what the linked python313.dll already does correctly.
// Raw-offset decoding only earns its cost once there's a real *foreign*
// CPython process to read across, and offset assumptions are exactly what
// broke between the original scanner's CPython 2.7 target and modern
// CPython anyway (e.g. PEP 683's immortal objects repurposed the refcount
// encoding by 3.12).
//
// Still templated on InProcessTransport to satisfy ObjectModelLike, but
// deliberately never calls io_.read<T>() -- every method below goes
// through the CPython C API against a PyObject* obtained by reinterpreting
// the Address directly (safe and correct in-process, per
// InProcessTransport's own doc comment: "the foreign heap is just this
// process's own memory").
class CPythonObjectModel : public heap_lens::ObjectModel<InProcessTransport> {
public:
    explicit CPythonObjectModel(InProcessTransport& io);

    std::optional<std::string> typeName(heap_lens::Address addr) override;
    bool isOpaque(const std::string& typeName) const override;
    heap_lens::ProbeResult<heap_lens::Value> decodePrimitive(heap_lens::Address addr,
                                                             const std::string& typeName) override;
    heap_lens::ProbeResult<heap_lens::Collection> decodeCollection(heap_lens::Address addr,
                                                                     const std::string& typeName) override;
    heap_lens::ProbeResult<std::vector<heap_lens::AttributeMember>> expandObject(
        heap_lens::Address addr, const std::string& typeName) override;

    // Type-name constants for CPython's own builtin types -- tp_name is
    // already exactly right for these ("int", "list", "dict", ...), so
    // they're returned verbatim rather than module-qualified. User-defined
    // classes from a fixture module instead get a "module.QualName" name
    // (see the .cpp for the split). Kept as constants so tests/policies can
    // refer to them by name instead of duplicating string literals.
    static constexpr const char* kBool = "bool";
    static constexpr const char* kInt = "int";
    static constexpr const char* kFloat = "float";
    static constexpr const char* kStr = "str";
    static constexpr const char* kBytes = "bytes";
    static constexpr const char* kNone = "NoneType";
    static constexpr const char* kList = "list";
    static constexpr const char* kTuple = "tuple";
    static constexpr const char* kDict = "dict";
    static constexpr const char* kSet = "set";
    static constexpr const char* kFrozenset = "frozenset";
    static constexpr const char* kFunction = "function";
    static constexpr const char* kModule = "module";
    static constexpr const char* kType = "type";
    static constexpr const char* kCode = "code";
    static constexpr const char* kCell = "cell";
    static constexpr const char* kBuiltinFunction = "builtin_function_or_method";
    static constexpr const char* kWeakref = "weakref";
    static constexpr const char* kFrame = "frame";
};

// Free contract check, per the spec's "concept-based static_assert"
// guidance: a misused/mismatched model fails to compile with a clear
// message rather than surfacing as a runtime crash.
static_assert(heap_lens::ObjectModelLike<CPythonObjectModel, InProcessTransport>,
              "CPythonObjectModel must implement heap_lens::ObjectModel<InProcessTransport>");

} // namespace heap_lens_fixtures
