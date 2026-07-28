// Launches fixtures/foreign/target/toy_target.cpp as a *separate OS
// process*, attaches to it with LiveProcessTransport (OpenProcess +
// ReadProcessMemory), and walks its known object graph through the
// unmodified engine -- the same proof fixtures/toy/ gives for the
// ObjectModel/Transport split, but for a genuinely foreign process instead
// of an in-process memcpy.

#include <windows.h>

#include <cstdio>

#include "foreign_process_harness.hpp"
#include "heap_lens/engine.hpp"
#include "heap_lens/value.hpp"
#include "heap_lens_fixtures/foreign_toy_object_model.hpp"
#include "heap_lens_fixtures/live_process_transport.hpp"
#include "test_harness.hpp"

using heap_lens::Address;
using heap_lens::Engine;
using heap_lens::Value;
using namespace heap_lens_fixtures;
using namespace heap_lens_test_support;

namespace {

void testForeignProcessGraphDecodesCorrectly() {
    const char* exePath = HEAP_LENS_FOREIGN_TOY_TARGET_PATH;
    ChildProcess child = launchForeignTarget(exePath);
    std::string handshakeText = readUntilForeignTargetReady(child.stdoutRead);
    ForeignTargetHandshake handshake = parseForeignTargetHandshake(handshakeText);

    HANDLE remoteProcess = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, FALSE, handshake.pid);
    CL_REQUIRE(remoteProcess != nullptr);

    {
        LiveProcessTransport io(remoteProcess);
        ForeignToyObjectModel model(io);
        Engine<LiveProcessTransport> engine(model);

        Value result = engine.expand(Address{handshake.rootAddr});
        CL_REQUIRE(result.kind() == Value::Kind::Object);

        // root.left: StringLeaf read across process boundaries.
        const Value& leftValue = memberOf(result, "left");
        CL_REQUIRE(leftValue.kind() == Value::Kind::String);
        CL_REQUIRE(leftValue.asString() == "hello from foreign process");

        // root.right: Node -> { left: ListBox[42, 7], right: Opaque }
        const Value& midValue = memberOf(result, "right");
        CL_REQUIRE(midValue.kind() == Value::Kind::Object);

        const Value& listValue = memberOf(midValue, "left");
        CL_REQUIRE(listValue.kind() == Value::Kind::List);
        const auto& items = listValue.asList();
        CL_REQUIRE(items.size() == 2);
        CL_REQUIRE(items[0].asInt() == 42);
        CL_REQUIRE(items[1].asInt() == 7);

        const Value& opaqueValue = memberOf(midValue, "right");
        CL_REQUIRE(opaqueValue.kind() == Value::Kind::UnexpandedReference);
        CL_REQUIRE(opaqueValue.asUnexpandedReference().typeName == ForeignToyObjectModel::kOpaque);
    }

    CloseHandle(remoteProcess);
    quitForeignTarget(child);
}

} // namespace

int main() {
    runTest("ForeignProcessGraphDecodesCorrectly", testForeignProcessGraphDecodesCorrectly);

    std::printf("\n%d passed, %d failed (assertions)\n", gPassCount, gFailCount);
    return gFailCount == 0 ? 0 : 1;
}
