// The strongest version of the "no contract" proof: fixtures/foreign/target_go_blind
// was authored by an isolated agent that never saw GoDynamicObjectModel's
// implementation, the other Go targets' struct shapes, or field names --
// only the bare wire handshake protocol (PID=/ROOT=/READY, then block on
// stdin). It independently chose its own domain (a vehicle depot), its own
// struct types (Depot/Vehicle/Employee/ServiceRecord), its own field names,
// and its own graph shape/depth/nil placement.
//
// This test points the SAME GoDynamicObjectModel used against
// target_go_dynamic (unmodified -- zero lines changed) at this new binary.
// Passing proves the reader's claim genuinely holds: it does not need
// whoever wrote it to have seen, written, or reverse-engineered the target
// program -- only the target's use of Go's own self-describing interface{}
// metadata.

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

void testGoBlindGraphDiscoveredWithoutContract() {
    const char* exePath = HEAP_LENS_FOREIGN_TOY_TARGET_GO_BLIND_PATH;
    ChildProcess child = launchForeignTarget(exePath);
    std::string handshakeText = readUntilForeignTargetReady(child.stdoutRead);
    ForeignTargetHandshake handshake = parseForeignTargetHandshake(handshakeText);

    HANDLE remoteProcess = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, FALSE, handshake.pid);
    CL_REQUIRE(remoteProcess != nullptr);

    {
        LiveProcessTransport io(remoteProcess);
        GoDynamicObjectModel model(io); // same class as the dynamic test; unmodified
        Engine<LiveProcessTransport> engine(model);

        // Depot "HQ"
        Value hq = engine.expand(Address{handshake.rootAddr});
        CL_REQUIRE(hq.kind() == Value::Kind::Object);
        CL_REQUIRE(memberOf(hq, "Name").asString() == "Harborview Depot");
        CL_REQUIRE(memberOf(hq, "Region").asString() == "Pacific Northwest");

        const Value& fleet = memberOf(hq, "Fleet");
        CL_REQUIRE(fleet.kind() == Value::Kind::List);
        const auto& items = fleet.asList();
        CL_REQUIRE(items.size() == 4);

        // Fleet[0]: Vehicle "A"
        CL_REQUIRE(items[0].kind() == Value::Kind::Object);
        CL_REQUIRE(memberOf(items[0], "VIN").asString() == "1HGCM82633A004352");
        CL_REQUIRE(memberOf(items[0], "Mileage").asInt() == 88213);

        const Value& serviceA = memberOf(items[0], "LastService");
        CL_REQUIRE(serviceA.kind() == Value::Kind::Object);
        CL_REQUIRE(memberOf(serviceA, "Description").asString() == "Brake pad replacement");
        CL_REQUIRE(memberOf(serviceA, "Cost").asInt() == 340);

        const Value& tech = memberOf(serviceA, "Technician");
        CL_REQUIRE(tech.kind() == Value::Kind::Object);
        CL_REQUIRE(memberOf(tech, "Name").asString() == "Marcus Webb");
        CL_REQUIRE(memberOf(tech, "Badge").asInt() == 2077);

        // Fleet[1]: Vehicle "B" -- explicit nil LastService
        CL_REQUIRE(items[1].kind() == Value::Kind::Object);
        CL_REQUIRE(memberOf(items[1], "VIN").asString() == "JH4KA7561PC008269");
        CL_REQUIRE(memberOf(items[1], "Mileage").asInt() == 152087);
        CL_REQUIRE(memberOf(items[1], "LastService").kind() == Value::Kind::Null);

        // Fleet[2]: bare int64
        CL_REQUIRE(items[2].kind() == Value::Kind::Int);
        CL_REQUIRE(items[2].asInt() == 37);

        // Fleet[3]: bare string
        CL_REQUIRE(items[3].kind() == Value::Kind::String);
        CL_REQUIRE(items[3].asString() == "awaiting inspection");

        // Depot.Manager
        const Value& manager = memberOf(hq, "Manager");
        CL_REQUIRE(manager.kind() == Value::Kind::Object);
        CL_REQUIRE(memberOf(manager, "Name").asString() == "Priya Nandakumar");
        CL_REQUIRE(memberOf(manager, "Badge").asInt() == 1042);
    }

    CloseHandle(remoteProcess);
    quitForeignTarget(child);
}

} // namespace

int main() {
    runTest("GoBlindGraphDiscoveredWithoutContract", testGoBlindGraphDiscoveredWithoutContract);

    std::printf("\n%d passed, %d failed (assertions)\n", gPassCount, gFailCount);
    return gFailCount == 0 ? 0 : 1;
}
