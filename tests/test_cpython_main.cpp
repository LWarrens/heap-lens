// Tests the engine against a *real* embedded CPython 3.13 interpreter,
// complementing tests/test_main.cpp's hand-built toy fixture. This fixture
// proves the engine's pipeline is correct against a real interpreter's real
// object graph, decoding via CPython's own public C API rather than raw
// offsets.
//
// Python.h must be the first include in this translation unit (transitively,
// via cpython_object_model.hpp) -- CPython's own header-ordering requirement.
#include "heap_lens_fixtures/cpython_object_model.hpp"
#include "heap_lens_fixtures/cpython_runtime.hpp"

#include <cstdio>
#include <stdexcept>
#include <string>

#include "heap_lens/engine.hpp"
#include "heap_lens/value.hpp"
#include "heap_lens_fixtures/toy_transport.hpp"
#include "test_harness.hpp"

using heap_lens::Address;
using heap_lens::Engine;
using heap_lens::EngineConfig;
using heap_lens::NodeVisitor;
using heap_lens::PropertyFilter;
using heap_lens::TypeHandler;
using heap_lens::Value;
using namespace heap_lens_fixtures;
using namespace heap_lens_test_support;

namespace {

// object_graph.py's user-defined classes are module-qualified by
// CPythonObjectModel::typeName() (their tp_name alone isn't unique/stable
// the way a builtin's is).
constexpr const char* kNodeType = "object_graph.Node";
constexpr const char* kPointType = "object_graph.Point";
constexpr const char* kSlottedType = "object_graph.Slotted";

// Every test's root is a name in fixture_scripts/object_graph.py's module
// dict; PyDict_GetItemString returns a *borrowed* ref valid as long as the
// module (kept alive for the whole test binary's run) is.
Address rootAddress(PyObject* moduleDict, const char* name) {
    PyObject* obj = PyDict_GetItemString(moduleDict, name);
    if (obj == nullptr) {
        throw std::runtime_error(std::string("fixture missing root: ") + name);
    }
    return addressOfPtr(obj);
}

// --- Test 1: DAG sharing is preserved through real __dict__-based
// expansion, not stubbed after first visit. ----------------------------------
void testDagSharingPreserved(PyObject* moduleDict) {
    InProcessTransport io;
    CPythonObjectModel model(io);
    Engine<InProcessTransport> engine(model);

    Value result = engine.expand(rootAddress(moduleDict, "dag_root"));
    CL_REQUIRE(result.kind() == Value::Kind::Object);

    const Value& underA = memberOf(memberOf(result, "left"), "left");
    const Value& underB = memberOf(memberOf(result, "right"), "left");

    CL_REQUIRE(underA.kind() == Value::Kind::Object);
    CL_REQUIRE(underB.kind() == Value::Kind::Object);
    CL_REQUIRE(memberOf(underA, "left").kind() == Value::Kind::Int);
    CL_REQUIRE(memberOf(underB, "left").kind() == Value::Kind::Int);
    CL_REQUIRE(memberOf(underA, "left").asInt() == 42);
    CL_REQUIRE(memberOf(underB, "left").asInt() == 42);
}

// --- Test 2: a genuine reference cycle yields exactly one cycle sentinel
// at the node that closes the loop. -------------------------------------
void testCycleProducesSingleSentinel(PyObject* moduleDict) {
    InProcessTransport io;
    CPythonObjectModel model(io);
    Engine<InProcessTransport> engine(model);

    Value result = engine.expand(rootAddress(moduleDict, "cycle_root"));
    const Value& cValue = memberOf(result, "left");
    CL_REQUIRE(cValue.kind() == Value::Kind::Object);

    const Value& dValue = memberOf(cValue, "left");
    CL_REQUIRE(dValue.kind() == Value::Kind::Object);

    const Value& backEdge = memberOf(dValue, "left");
    CL_REQUIRE(backEdge.kind() == Value::Kind::Cycle);
    CL_REQUIRE(backEdge.asCycle().address == rootAddress(moduleDict, "_c"));
    CL_REQUIRE(backEdge.asCycle().typeName == kNodeType);
}

// --- Test 3: custom low depth limit, plus a primitive sitting exactly at
// the boundary still resolves (primitives decode before the depth check). --
void testDepthLimitAndPrimitiveBeforeDepthCheck(PyObject* moduleDict) {
    InProcessTransport io;
    CPythonObjectModel model(io);
    EngineConfig config;
    config.defaultDepthLimit = 2; // depth 1 and 2 fully expandable; depth 3 is not

    Engine<InProcessTransport> engine(model, config);

    Value result = engine.expand(rootAddress(moduleDict, "depth_root"));
    const Value& midValue = memberOf(result, "left");
    CL_REQUIRE(midValue.kind() == Value::Kind::Object);

    const Value& leafValue = memberOf(midValue, "left");
    CL_REQUIRE(leafValue.kind() == Value::Kind::Int);
    CL_REQUIRE(leafValue.asInt() == 99);

    const Value& deepValue = memberOf(midValue, "right");
    CL_REQUIRE(deepValue.kind() == Value::Kind::DepthLimit);
    CL_REQUIRE(deepValue.asDepthLimit().typeName == kNodeType);
}

// --- Test 4: the *default* depth limit (32) truncates a deep chain at the
// expected node. --------------------------------------------------------
void testDefaultDepthLimitOnDeepChain(PyObject* moduleDict) {
    InProcessTransport io;
    CPythonObjectModel model(io);
    Engine<InProcessTransport> engine(model); // default EngineConfig: defaultDepthLimit == 32

    Value result = engine.expand(rootAddress(moduleDict, "deep_chain_root"));
    const Value* current = &result;
    // deep_chain_root is depth 1; 31 "left" hops reach depth 32, which must
    // still be a fully-expanded Object (32 is not > 32).
    for (int i = 0; i < 31; ++i) {
        CL_REQUIRE(current->kind() == Value::Kind::Object);
        current = &memberOf(*current, "left");
    }
    CL_REQUIRE(current->kind() == Value::Kind::Object);
    const Value& next = memberOf(*current, "left"); // depth 33: over budget
    CL_REQUIRE(next.kind() == Value::Kind::DepthLimit);
}

// --- Test 5 & 6: opaque short-circuits for a function and a module. -------
void testOpaqueFunctionShortCircuit(PyObject* moduleDict) {
    InProcessTransport io;
    CPythonObjectModel model(io);
    Engine<InProcessTransport> engine(model);

    Value result = engine.expand(rootAddress(moduleDict, "opaque_fn_root"));
    const Value& fnValue = memberOf(result, "left");
    CL_REQUIRE(fnValue.kind() == Value::Kind::UnexpandedReference);
    CL_REQUIRE(fnValue.asUnexpandedReference().typeName == CPythonObjectModel::kFunction);
}

void testOpaqueModuleShortCircuit(PyObject* moduleDict) {
    InProcessTransport io;
    CPythonObjectModel model(io);
    Engine<InProcessTransport> engine(model);

    Value result = engine.expand(rootAddress(moduleDict, "opaque_module_root"));
    const Value& moduleValue = memberOf(result, "left");
    CL_REQUIRE(moduleValue.kind() == Value::Kind::UnexpandedReference);
    CL_REQUIRE(moduleValue.asUnexpandedReference().typeName == CPythonObjectModel::kModule);
}

// --- Test 7: list + dict collection decode, including string dict keys
// recursed as their own String-valued nodes. ------------------------------
void testCollectionDecode(PyObject* moduleDict) {
    InProcessTransport io;
    CPythonObjectModel model(io);
    Engine<InProcessTransport> engine(model);

    Value result = engine.expand(rootAddress(moduleDict, "collection_root"));

    const Value& listValue = memberOf(result, "left");
    CL_REQUIRE(listValue.kind() == Value::Kind::List);
    const auto& items = listValue.asList();
    CL_REQUIRE(items.size() == 3);
    CL_REQUIRE(items[0].asInt() == 1);
    CL_REQUIRE(items[1].asInt() == 2);
    CL_REQUIRE(items[2].asInt() == 3);

    const Value& dictValue = memberOf(result, "right");
    CL_REQUIRE(dictValue.kind() == Value::Kind::Map);
    const auto& entries = dictValue.asMap();
    CL_REQUIRE(entries.size() == 2);
    CL_REQUIRE(entries[0].key.kind() == Value::Kind::String);
    CL_REQUIRE(entries[0].key.asString() == "a");
    CL_REQUIRE(entries[0].value.asInt() == 1);
    CL_REQUIRE(entries[1].key.asString() == "b");
    CL_REQUIRE(entries[1].value.asInt() == 2);
}

// --- Test 8: generic __dict__ expansion beyond the Node left/right shape. -
void testCustomClassAttributes(PyObject* moduleDict) {
    InProcessTransport io;
    CPythonObjectModel model(io);
    Engine<InProcessTransport> engine(model);

    Value result = engine.expand(rootAddress(moduleDict, "custom_attrs_root"));
    CL_REQUIRE(result.kind() == Value::Kind::Object);
    CL_REQUIRE(memberOf(result, "x").asInt() == 1);
    CL_REQUIRE(memberOf(result, "y").asInt() == 2);
    CL_REQUIRE(memberOf(result, "z").asInt() == 3);
    (void)kPointType; // documents the expected typeName; not asserted directly here
}

// --- Test 9: a __slots__-only class has no __dict__ and must degrade to
// an unexpanded reference rather than crashing or vanishing. ---------------
void testSlottedClassDegradesToReference(PyObject* moduleDict) {
    InProcessTransport io;
    CPythonObjectModel model(io);
    Engine<InProcessTransport> engine(model);

    Value result = engine.expand(rootAddress(moduleDict, "slotted_root"));
    const Value& slottedValue = memberOf(result, "left");
    CL_REQUIRE(slottedValue.kind() == Value::Kind::UnexpandedReference);
    CL_REQUIRE(slottedValue.asUnexpandedReference().typeName == kSlottedType);
}

// --- Test 10: policy hooks (PropertyFilter + TypeHandler) against real
// CPython objects, mirroring test_main.cpp's testPolicyHooks. --------------
class ExcludeRightFilter : public PropertyFilter {
public:
    bool shouldIncludeProperty(const std::string& key) const override { return key != "right"; }
    bool shouldIgnoreType(const std::string& typeName) const override {
        return typeName == CPythonObjectModel::kList;
    }
};

class AnnotatingHandler : public TypeHandler<InProcessTransport> {
public:
    explicit AnnotatingHandler(InProcessTransport& io) : TypeHandler<InProcessTransport>(io) {}

    void afterExpand(Value& built, Address /*addr*/, const std::string& typeName, NodeVisitor& /*recurse*/) override {
        if (typeName != kNodeType) {
            return;
        }
        auto members = built.asObject();
        members.push_back(Value::Member{"annotated", Value::boolean(true)});
        built = Value::object(std::move(members));
    }
};

void testPolicyHooks(PyObject* moduleDict) {
    InProcessTransport io;
    CPythonObjectModel model(io);
    ExcludeRightFilter filter;
    AnnotatingHandler handler(io);
    Engine<InProcessTransport> engine(model, EngineConfig{}, &filter, &handler);

    Value result = engine.expand(rootAddress(moduleDict, "policy_root"));
    CL_REQUIRE(hasMember(result, "left"));
    CL_REQUIRE(!hasMember(result, "right"));
    CL_REQUIRE(memberOf(result, "left").asInt() == 7);
    CL_REQUIRE(hasMember(result, "annotated"));
    CL_REQUIRE(memberOf(result, "annotated").asBool() == true);

    Value result2 = engine.expand(rootAddress(moduleDict, "policy_list_root"));
    const Value& listValue = memberOf(result2, "left");
    CL_REQUIRE(listValue.kind() == Value::Kind::UnexpandedReference);
    CL_REQUIRE(listValue.asUnexpandedReference().typeName == CPythonObjectModel::kList);
}

} // namespace

int main() {
    PyInterpreter interpreter;

#ifndef HEAP_LENS_CPYTHON_FIXTURE_SCRIPT_DIR
#error "HEAP_LENS_CPYTHON_FIXTURE_SCRIPT_DIR must be defined by CMakeLists.txt"
#endif
    const std::string scriptPath = std::string(HEAP_LENS_CPYTHON_FIXTURE_SCRIPT_DIR) + "/object_graph.py";
    PyObjectRef module = interpreter.execModuleFromFile(scriptPath, "object_graph");
    PyObject* moduleDict = PyModule_GetDict(module.get()); // borrowed, valid while module is alive

    runTest("DagSharingPreserved", [&] { testDagSharingPreserved(moduleDict); });
    runTest("CycleProducesSingleSentinel", [&] { testCycleProducesSingleSentinel(moduleDict); });
    runTest("DepthLimitAndPrimitiveBeforeDepthCheck", [&] { testDepthLimitAndPrimitiveBeforeDepthCheck(moduleDict); });
    runTest("DefaultDepthLimitOnDeepChain", [&] { testDefaultDepthLimitOnDeepChain(moduleDict); });
    runTest("OpaqueFunctionShortCircuit", [&] { testOpaqueFunctionShortCircuit(moduleDict); });
    runTest("OpaqueModuleShortCircuit", [&] { testOpaqueModuleShortCircuit(moduleDict); });
    runTest("CollectionDecode", [&] { testCollectionDecode(moduleDict); });
    runTest("CustomClassAttributes", [&] { testCustomClassAttributes(moduleDict); });
    runTest("SlottedClassDegradesToReference", [&] { testSlottedClassDegradesToReference(moduleDict); });
    runTest("PolicyHooks", [&] { testPolicyHooks(moduleDict); });

    std::printf("\n%d passed, %d failed (assertions)\n", gPassCount, gFailCount);
    return gFailCount == 0 ? 0 : 1;
}
