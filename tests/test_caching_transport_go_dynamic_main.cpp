// The proof that generation-based invalidation actually matters: unlike
// the in-process toy fixture (whose memory can only change because *this
// test* changes it), fixtures/foreign/target_go_dynamic is a genuinely
// separate, live process. We mutate a value in place inside that other
// process -- same address, same size, same shape, only the payload
// changes -- and show that CachingTransport<LiveProcessTransport> keeps
// serving the old value until bumpGeneration() is called, per the
// stage-4 kickoff brief's non-negotiable design principle (generation
// counter, not a structural proxy for freshness).
//
// This talks to CachingTransport directly (read<T>/readBytes at a known
// address) rather than through Engine<CachingTransport<...>> +
// GoDynamicObjectModel: GoDynamicObjectModel is written as
// ObjectModel<LiveProcessTransport> specifically (not templated on
// Transport), so it cannot be pointed at Engine<CachingTransport<
// LiveProcessTransport>> without changing GoDynamicObjectModel's public
// interface -- which the brief explicitly says is a finding to write down,
// not a change to make unilaterally. Exercising the caching Transport layer
// directly against a live target is sufficient to prove this module's
// contract; it does not need the object model in the loop.

#include <windows.h>

#include <cstdint>
#include <cstdio>

#include "foreign_process_harness.hpp"
#include "heap_lens/caching_transport.hpp"
#include "heap_lens_fixtures/live_process_transport.hpp"
#include "test_harness.hpp"

using heap_lens::Address;
using heap_lens::CachingTransport;
using heap_lens::CachingTransportLike;
using heap_lens::MemoryReadable;
using namespace heap_lens_fixtures;
using namespace heap_lens_test_support;

// CachingTransport<LiveProcessTransport> must satisfy MemoryReadable (so
// Engine<CachingTransport<LiveProcessTransport>> would compile unmodified
// against a *templated* ObjectModel, even though this file doesn't
// exercise that path -- see the file-level comment) and CachingTransportLike.
static_assert(MemoryReadable<CachingTransport<LiveProcessTransport>>,
              "CachingTransport<LiveProcessTransport> must satisfy MemoryReadable");
static_assert(CachingTransportLike<CachingTransport<LiveProcessTransport>, LiveProcessTransport>,
              "CachingTransport<LiveProcessTransport> must satisfy CachingTransportLike");

namespace {

constexpr std::int64_t kInitialValue = 100000;
constexpr std::int64_t kMutatedValue = 222222;

// --- Behaviors 1-4 from the brief: stale-until-bumped, then fresh. --------
void testStaleUntilGenerationBumped() {
    const char* exePath = HEAP_LENS_FOREIGN_TOY_TARGET_GO_DYNAMIC_PATH;
    ChildProcess child = launchForeignTarget(exePath);
    std::string handshakeText = readUntilForeignTargetReady(child.stdoutRead);
    ForeignTargetHandshake handshake = parseForeignTargetHandshake(handshakeText);
    CL_REQUIRE(handshake.mutableAddr != 0);

    HANDLE remoteProcess = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, FALSE, handshake.pid);
    CL_REQUIRE(remoteProcess != nullptr);

    {
        LiveProcessTransport io(remoteProcess);
        CachingTransport<LiveProcessTransport>::Config config;
        config.maxGenerationLag = 0; // strictest setting; the default is 1
        CachingTransport<LiveProcessTransport> cache(io, config);
        const Address addr{handshake.mutableAddr};

        // 1. Read once, confirm the initial value.
        auto initial = cache.read<std::int64_t>(addr);
        CL_REQUIRE(initial.has_value());
        CL_REQUIRE(*initial == kInitialValue);

        // 2. Trigger the in-place mutation in the *other* process.
        sendLineToForeignTarget(child, "mutate");
        std::string reply = readLineFromForeignTarget(child.stdoutRead);
        CL_REQUIRE(reply == "MUTATED");

        // 3. Read again WITHOUT bumpGeneration(): the cache must still
        // serve the OLD value. This is expected, documented cache
        // behavior, not a bug.
        auto stillCached = cache.read<std::int64_t>(addr);
        CL_REQUIRE(stillCached.has_value());
        CL_REQUIRE(*stillCached == kInitialValue);

        // 4. bumpGeneration(), then read again: must now see the NEW value.
        cache.bumpGeneration();
        auto refreshed = cache.read<std::int64_t>(addr);
        CL_REQUIRE(refreshed.has_value());
        CL_REQUIRE(*refreshed == kMutatedValue);
    }

    CloseHandle(remoteProcess);
    quitForeignTarget(child);
}

// --- Behavior 5 from the brief: an explicit, opt-in maxGenerationLag > 0
// tolerates a bounded number of bumpGeneration() calls before an entry is
// treated as stale, and is exceeded (a real miss + fresh value) once the
// lag is surpassed. --------------------------------------------------------
void testMaxGenerationLagTolerance() {
    const char* exePath = HEAP_LENS_FOREIGN_TOY_TARGET_GO_DYNAMIC_PATH;
    ChildProcess child = launchForeignTarget(exePath);
    std::string handshakeText = readUntilForeignTargetReady(child.stdoutRead);
    ForeignTargetHandshake handshake = parseForeignTargetHandshake(handshakeText);
    CL_REQUIRE(handshake.mutableAddr != 0);

    HANDLE remoteProcess = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, FALSE, handshake.pid);
    CL_REQUIRE(remoteProcess != nullptr);

    {
        LiveProcessTransport io(remoteProcess);
        CachingTransport<LiveProcessTransport>::Config config;
        config.maxGenerationLag = 2; // explicit, opt-in tolerance -- not the default
        CachingTransport<LiveProcessTransport> cache(io, config);
        const Address addr{handshake.mutableAddr};

        auto initial = cache.read<std::int64_t>(addr);
        CL_REQUIRE(initial.has_value());
        CL_REQUIRE(*initial == kInitialValue);
        CL_REQUIRE(cache.stats().misses == 1);

        sendLineToForeignTarget(child, "mutate");
        std::string reply = readLineFromForeignTarget(child.stdoutRead);
        CL_REQUIRE(reply == "MUTATED");

        // Two bumps, still within the lag of 2: the entry (cached at
        // generation 0) is still considered valid, so this is a HIT and
        // still returns the stale, pre-mutation value.
        cache.bumpGeneration(); // generation 1, gap = 1 <= 2
        cache.bumpGeneration(); // generation 2, gap = 2 <= 2
        auto withinLag = cache.read<std::int64_t>(addr);
        CL_REQUIRE(withinLag.has_value());
        CL_REQUIRE(*withinLag == kInitialValue);
        CL_REQUIRE(cache.stats().hits == 1);
        CL_REQUIRE(cache.stats().misses == 1); // no new miss: still a hit

        // A third bump exceeds the lag (gap = 3 > 2): the entry is now
        // stale, forcing a miss and a fresh read that observes the
        // mutation.
        cache.bumpGeneration(); // generation 3, gap = 3 > 2
        auto beyondLag = cache.read<std::int64_t>(addr);
        CL_REQUIRE(beyondLag.has_value());
        CL_REQUIRE(*beyondLag == kMutatedValue);
        CL_REQUIRE(cache.stats().misses == 2); // evicted/refetched
    }

    CloseHandle(remoteProcess);
    quitForeignTarget(child);
}

} // namespace

int main() {
    runTest("StaleUntilGenerationBumped", testStaleUntilGenerationBumped);
    runTest("MaxGenerationLagTolerance", testMaxGenerationLagTolerance);

    std::printf("\n%d passed, %d failed (assertions)\n", gPassCount, gFailCount);
    return gFailCount == 0 ? 0 : 1;
}
