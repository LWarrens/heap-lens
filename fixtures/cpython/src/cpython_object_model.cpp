#include "heap_lens_fixtures/cpython_object_model.hpp"

#include <cstddef>
#include <cstring>

#include "heap_lens_fixtures/cpython_refs.hpp"

namespace heap_lens_fixtures {

using heap_lens::Address;
using heap_lens::AttributeMember;
using heap_lens::Collection;
using heap_lens::CollectionEntry;
using heap_lens::CollectionKind;
using heap_lens::ProbeResult;
using heap_lens::Value;

namespace {

PyObject* pyObjectAt(Address addr) {
    return reinterpret_cast<PyObject*>(static_cast<std::uintptr_t>(addr));
}

bool isKnownBuiltinTpName(const std::string& tpName) {
    static const char* const kKnown[] = {
        CPythonObjectModel::kBool,     CPythonObjectModel::kInt,          CPythonObjectModel::kFloat,
        CPythonObjectModel::kStr,      CPythonObjectModel::kBytes,        CPythonObjectModel::kNone,
        CPythonObjectModel::kList,     CPythonObjectModel::kTuple,        CPythonObjectModel::kDict,
        CPythonObjectModel::kSet,      CPythonObjectModel::kFrozenset,    CPythonObjectModel::kFunction,
        CPythonObjectModel::kModule,   CPythonObjectModel::kType,         CPythonObjectModel::kCode,
        CPythonObjectModel::kCell,     CPythonObjectModel::kBuiltinFunction,
        CPythonObjectModel::kWeakref,  CPythonObjectModel::kFrame,
    };
    for (const char* known : kKnown) {
        if (tpName == known) {
            return true;
        }
    }
    return false;
}

// "module.QualName" for a user-defined class, falling back to tp_name if
// either attribute lookup fails (shouldn't happen for classes defined in
// the fixture module, but this is a decode path, not a place to crash).
std::string qualifiedClassName(PyTypeObject* type) {
    PyObject* typeObj = reinterpret_cast<PyObject*>(type);
    PyObjectRef moduleAttr(PyObject_GetAttrString(typeObj, "__module__"));
    PyObjectRef qualnameAttr(PyObject_GetAttrString(typeObj, "__qualname__"));
    if (!moduleAttr || !qualnameAttr) {
        PyErr_Clear();
        return type->tp_name;
    }
    const char* moduleStr = PyUnicode_AsUTF8(moduleAttr.get());
    const char* qualnameStr = PyUnicode_AsUTF8(qualnameAttr.get());
    if (moduleStr == nullptr || qualnameStr == nullptr) {
        PyErr_Clear();
        return type->tp_name;
    }
    return std::string(moduleStr) + "." + qualnameStr;
}

} // namespace

CPythonObjectModel::CPythonObjectModel(InProcessTransport& io) : heap_lens::ObjectModel<InProcessTransport>(io) {}

std::optional<std::string> CPythonObjectModel::typeName(Address addr) {
    if (heap_lens::isNull(addr)) {
        return std::nullopt;
    }
    PyObject* obj = pyObjectAt(addr);
    PyTypeObject* type = Py_TYPE(obj);
    const std::string tpName = type->tp_name;
    if (isKnownBuiltinTpName(tpName)) {
        return tpName;
    }
    return qualifiedClassName(type);
}

bool CPythonObjectModel::isOpaque(const std::string& typeName) const {
    return typeName == kFunction || typeName == kModule || typeName == kType || typeName == kCode ||
           typeName == kCell || typeName == kBuiltinFunction || typeName == kWeakref || typeName == kFrame;
}

ProbeResult<Value> CPythonObjectModel::decodePrimitive(Address addr, const std::string& typeName) {
    using PV = ProbeResult<Value>;
    PyObject* obj = pyObjectAt(addr);

    if (typeName == kBool) {
        return PV::ok(Value::boolean(obj == Py_True));
    }
    if (typeName == kInt) {
        long long v = PyLong_AsLongLong(obj);
        if (v == -1 && PyErr_Occurred()) {
            // Arbitrary-precision int too large for int64_t: a documented
            // scoping limitation, not a bug. It *is* an int (the type
            // applied) whose value we couldn't extract, so this is
            // Unreadable, not NotApplicable -- the engine degrades it to an
            // Unreadable reference rather than trying to expand an int.
            PyErr_Clear();
            return PV::unreadable();
        }
        return PV::ok(Value::integer(static_cast<std::int64_t>(v)));
    }
    if (typeName == kFloat) {
        double v = PyFloat_AsDouble(obj);
        if (v == -1.0 && PyErr_Occurred()) {
            PyErr_Clear();
            return PV::unreadable();
        }
        return PV::ok(Value::real(v));
    }
    if (typeName == kStr) {
        const char* s = PyUnicode_AsUTF8(obj);
        if (s == nullptr) {
            PyErr_Clear();
            return PV::unreadable();
        }
        return PV::ok(Value::str(std::string(s)));
    }
    if (typeName == kBytes) {
        char* buf = nullptr;
        Py_ssize_t len = 0;
        if (PyBytes_AsStringAndSize(obj, &buf, &len) != 0) {
            PyErr_Clear();
            return PV::unreadable();
        }
        std::vector<std::byte> bytes(static_cast<std::size_t>(len));
        std::memcpy(bytes.data(), buf, static_cast<std::size_t>(len));
        return PV::ok(Value::bytes(std::move(bytes)));
    }
    if (typeName == kNone) {
        return PV::ok(Value::null());
    }
    return PV::notApplicable();
}

ProbeResult<Collection> CPythonObjectModel::decodeCollection(Address addr, const std::string& typeName) {
    PyObject* obj = pyObjectAt(addr);

    if (typeName == kList || typeName == kTuple) {
        const Py_ssize_t n = (typeName == kList) ? PyList_GET_SIZE(obj) : PyTuple_GET_SIZE(obj);
        Collection collection;
        collection.kind = CollectionKind::Sequence;
        collection.entries.reserve(static_cast<std::size_t>(n));
        for (Py_ssize_t i = 0; i < n; ++i) {
            PyObject* item = (typeName == kList) ? PyList_GET_ITEM(obj, i) : PyTuple_GET_ITEM(obj, i);
            collection.entries.push_back(CollectionEntry{std::nullopt, addressOfPtr(item)});
        }
        return ProbeResult<Collection>::ok(std::move(collection));
    }

    if (typeName == kDict) {
        Collection collection;
        collection.kind = CollectionKind::Mapping;
        Py_ssize_t pos = 0;
        PyObject* key = nullptr;
        PyObject* value = nullptr;
        while (PyDict_Next(obj, &pos, &key, &value)) {
            collection.entries.push_back(CollectionEntry{addressOfPtr(key), addressOfPtr(value)});
        }
        return ProbeResult<Collection>::ok(std::move(collection));
    }

    if (typeName == kSet || typeName == kFrozenset) {
        Collection collection;
        collection.kind = CollectionKind::Sequence;
        PyObjectRef iter(PyObject_GetIter(obj));
        if (!iter) {
            PyErr_Clear();
            return ProbeResult<Collection>::unreadable();
        }
        while (true) {
            // PyIter_Next returns a *new* reference per element; the set
            // already owns the element independently, so dropping this
            // extra ref immediately (PyObjectRef's destructor) just returns
            // the refcount to the set's own baseline -- the object stays
            // alive as long as the set (and thus the fixture module) does.
            PyObjectRef item(PyIter_Next(iter.get()));
            if (!item) {
                break;
            }
            collection.entries.push_back(CollectionEntry{std::nullopt, addressOfPtr(item.get())});
        }
        if (PyErr_Occurred()) {
            PyErr_Clear();
            return ProbeResult<Collection>::unreadable();
        }
        return ProbeResult<Collection>::ok(std::move(collection));
    }

    return ProbeResult<Collection>::notApplicable();
}

ProbeResult<std::vector<AttributeMember>> CPythonObjectModel::expandObject(Address addr,
                                                                            const std::string& typeName) {
    using PR = ProbeResult<std::vector<AttributeMember>>;
    (void)typeName;
    PyObject* obj = pyObjectAt(addr);
    PyObjectRef dict(PyObject_GetAttrString(obj, "__dict__"));
    if (!dict || !PyDict_Check(dict.get())) {
        // No __dict__ at all (e.g. a __slots__-only class): not a
        // generically-expandable shape -> NotApplicable, which the engine
        // reports as StopReason::Unexpandable, same as any other object we
        // saw but couldn't open.
        PyErr_Clear();
        return PR::notApplicable();
    }
    std::vector<AttributeMember> members;
    Py_ssize_t pos = 0;
    PyObject* key = nullptr;
    PyObject* value = nullptr;
    while (PyDict_Next(dict.get(), &pos, &key, &value)) {
        const char* name = PyUnicode_AsUTF8(key);
        if (name == nullptr) {
            PyErr_Clear();
            continue;
        }
        members.push_back(AttributeMember{std::string(name), addressOfPtr(value)});
    }
    return PR::ok(std::move(members));
}

} // namespace heap_lens_fixtures
