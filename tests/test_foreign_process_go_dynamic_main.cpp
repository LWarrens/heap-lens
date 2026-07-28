// The "no contract" proof: launches fixtures/foreign/target_go_dynamic
// (a Go process) and decodes its object graph with GoDynamicObjectModel,
// which hardcodes zero knowledge of the target's domain types -- no field
// names, no struct offsets, nothing about "Node"/"Label"/"Value" at all.
// Everything it knows is Go's own runtime ABI (interface{}/abi.Type/
// abi.StructType), the same self-describing metadata `reflect` is built
// on. Field names and the graph's shape are discovered by walking that
// metadata at read time -- contrast with test_foreign_process_go_main.cpp,
// which reads a *hand-rolled, pre-agreed* struct layout (the "static"
// case).

#include <windows.h>

#include <cstdio>

#include "foreign_process_harness.hpp"
#include "heap_lens/engine.hpp"
#include "heap_lens/value.hpp"
#include "heap_lens_fixtures/go_dynamic_object_model.hpp"
#include "heap_lens_fixtures/live_process_transport.hpp"
#include "test_harness.hpp"

using heap_lens::Address;
using heap_lens::Engine;
using heap_lens::Value;
using namespace heap_lens_fixtures;
using namespace heap_lens_test_support;

namespace {

void testGoDynamicGraphDiscoveredWithoutContract() {
    const char* exePath = HEAP_LENS_FOREIGN_TOY_TARGET_GO_DYNAMIC_PATH;
    ChildProcess child = launchForeignTarget(exePath);
    std::string handshakeText = readUntilForeignTargetReady(child.stdoutRead);
    ForeignTargetHandshake handshake = parseForeignTargetHandshake(handshakeText);

    HANDLE remoteProcess = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, FALSE, handshake.pid);
    CL_REQUIRE(remoteProcess != nullptr);

    {
        LiveProcessTransport io(remoteProcess);
        GoDynamicObjectModel model(io); // knows nothing about Node/Label/Value/Children
        Engine<LiveProcessTransport> engine(model);

        Value root = engine.expand(Address{handshake.rootAddr});
        CL_REQUIRE(root.kind() == Value::Kind::Object);

        CL_REQUIRE(memberOf(root, "Label").kind() == Value::Kind::String);
        CL_REQUIRE(memberOf(root, "Label").asString() == "root");
        CL_REQUIRE(memberOf(root, "Value").kind() == Value::Kind::Int);
        CL_REQUIRE(memberOf(root, "Value").asInt() == 1);

        const Value& children = memberOf(root, "Children");
        CL_REQUIRE(children.kind() == Value::Kind::List);
        const auto& items = children.asList();
        CL_REQUIRE(items.size() == 4);

        // items[0]: child-a (Node, Value=2, Children=nil)
        CL_REQUIRE(items[0].kind() == Value::Kind::Object);
        CL_REQUIRE(memberOf(items[0], "Label").asString() == "child-a");
        CL_REQUIRE(memberOf(items[0], "Value").asInt() == 2);
        CL_REQUIRE(memberOf(items[0], "Children").kind() == Value::Kind::Null);

        // items[1]: a bare int64 leaf
        CL_REQUIRE(items[1].kind() == Value::Kind::Int);
        CL_REQUIRE(items[1].asInt() == 42);

        // items[2]: a bare string leaf
        CL_REQUIRE(items[2].kind() == Value::Kind::String);
        CL_REQUIRE(items[2].asString() == "a leaf string");

        // items[3]: child-b (Node, Value=3, Children=[grandchild])
        CL_REQUIRE(items[3].kind() == Value::Kind::Object);
        CL_REQUIRE(memberOf(items[3], "Label").asString() == "child-b");
        CL_REQUIRE(memberOf(items[3], "Value").asInt() == 3);

        const Value& grandchildren = memberOf(items[3], "Children");
        CL_REQUIRE(grandchildren.kind() == Value::Kind::List);
        CL_REQUIRE(grandchildren.asList().size() == 1);
        const Value& grandchild = grandchildren.asList()[0];
        CL_REQUIRE(grandchild.kind() == Value::Kind::Object);
        CL_REQUIRE(memberOf(grandchild, "Label").asString() == "grandchild");
        CL_REQUIRE(memberOf(grandchild, "Value").asInt() == 4);
        CL_REQUIRE(memberOf(grandchild, "Children").kind() == Value::Kind::Null);
    }

    CloseHandle(remoteProcess);
    quitForeignTarget(child);
}

} // namespace

int main() {
    runTest("GoDynamicGraphDiscoveredWithoutContract", testGoDynamicGraphDiscoveredWithoutContract);

    std::printf("\n%d passed, %d failed (assertions)\n", gPassCount, gFailCount);
    return gFailCount == 0 ? 0 : 1;
}
