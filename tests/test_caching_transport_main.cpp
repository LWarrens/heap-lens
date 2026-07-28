// Toy-fixture (in-process) coverage for CachingTransport: correctness of
// page assembly across a configured page boundary and LRU eviction under
// pressure. The in-process fixtures/toy/ transport is sufficient for that
// part -- no need for the foreign-process harness there. Generation-invalidation
// against a genuinely *live, externally mutating* target is covered
// separately in tests/test_caching_transport_go_dynamic_main.cpp, since an
// in-process fixture can't have its memory change behind the reader's back
// the same way a real second process can.
//
// This file also includes a lightweight in-process generation-invalidation
// smoke test (mutating a local variable directly, since this transport reads
// this process's own memory) as a fast sanity check of the same-generation
// staleness contract -- it is not a substitute for the cross-process proof.

#include <cstdint>
#include <cstdio>

#include "heap_lens/caching_transport.hpp"
#include "heap_lens/engine.hpp"
#include "heap_lens_fixtures/toy_transport.hpp"
#include "test_harness.hpp"

using heap_lens::Address;
using heap_lens::CachingTransport;
using heap_lens::CachingTransportLike;
using heap_lens::MemoryReadable;
using namespace heap_lens_fixtures;
using namespace heap_lens_test_support;

// CachingTransport<InProcessTransport> must itself satisfy MemoryReadable
// (so Engine<CachingTransport<Inner>> compiles unmodified) and expose the
// generation-control surface CachingTransportLike documents.
static_assert(MemoryReadable<CachingTransport<InProcessTransport>>,
              "CachingTransport<InProcessTransport> must satisfy MemoryReadable");
static_assert(CachingTransportLike<CachingTransport<InProcessTransport>, InProcessTransport>,
              "CachingTransport<InProcessTransport> must satisfy CachingTransportLike");
static_assert(heap_lens::MemoryReadable<CachingTransport<CachingTransport<InProcessTransport>>>,
              "CachingTransport must remain MemoryReadable even when composed with itself");

namespace {

void testBasicReadThroughAndHitMiss() {
    std::int64_t value = 123456789;
    InProcessTransport io;
    CachingTransport<InProcessTransport> cache(io);
    Address addr = addressOfPtr(&value);

    auto first = cache.read<std::int64_t>(addr);
    CL_REQUIRE(first.has_value());
    CL_REQUIRE(*first == 123456789);
    CL_REQUIRE(cache.stats().misses == 1);
    CL_REQUIRE(cache.stats().hits == 0);

    auto second = cache.read<std::int64_t>(addr);
    CL_REQUIRE(second.has_value());
    CL_REQUIRE(*second == 123456789);
    CL_REQUIRE(cache.stats().hits == 1);
    CL_REQUIRE(cache.stats().misses == 1);
}

// --- Page-boundary assembly: a read spanning two configured pages must be
// stitched together correctly and must touch (miss) both pages once, then
// hit both pages on re-read. ------------------------------------------------
void testPageBoundaryReadAssemblesAcrossPages() {
    alignas(16) unsigned char buf[32];
    for (int i = 0; i < 32; ++i) {
        buf[i] = static_cast<unsigned char>(i);
    }
    CL_REQUIRE((reinterpret_cast<std::uintptr_t>(buf) % 16) == 0);

    InProcessTransport io;
    CachingTransport<InProcessTransport>::Config config;
    config.pageSize = 16;
    CachingTransport<InProcessTransport> cache(io, config);

    Address bufAddr = addressOfPtr(buf);
    Address spanStart = Address{static_cast<std::uintptr_t>(bufAddr) + 12}; // [12,20) crosses byte 16

    auto bytes = cache.readBytes(spanStart, 8);
    CL_REQUIRE(bytes.has_value());
    CL_REQUIRE(bytes->size() == 8);
    for (int i = 0; i < 8; ++i) {
        CL_REQUIRE(static_cast<unsigned char>((*bytes)[static_cast<std::size_t>(i)]) ==
                   static_cast<unsigned char>(12 + i));
    }
    CL_REQUIRE(cache.stats().misses == 2); // two distinct 16-byte pages touched
    CL_REQUIRE(cache.stats().hits == 0);

    auto bytes2 = cache.readBytes(spanStart, 8);
    CL_REQUIRE(bytes2.has_value());
    CL_REQUIRE(*bytes2 == *bytes);
    CL_REQUIRE(cache.stats().misses == 2); // no new misses
    CL_REQUIRE(cache.stats().hits == 2);   // both pages served from cache
}

// --- LRU eviction under pressure: exceeding maxCachedPages evicts the
// least-recently-used page, not an arbitrary one. --------------------------
void testEvictionUnderPressure() {
    alignas(64) unsigned char buf[64];
    for (int i = 0; i < 64; ++i) {
        buf[i] = static_cast<unsigned char>(i);
    }

    InProcessTransport io;
    CachingTransport<InProcessTransport>::Config config;
    config.pageSize = 16;
    config.maxCachedPages = 2;
    CachingTransport<InProcessTransport> cache(io, config);

    const auto base = static_cast<std::uintptr_t>(addressOfPtr(buf));
    auto pageAddr = [&](std::uintptr_t i) { return Address{base + i * 16}; };

    CL_REQUIRE(cache.read<std::uint8_t>(pageAddr(0)).has_value());
    CL_REQUIRE(cache.read<std::uint8_t>(pageAddr(1)).has_value());
    CL_REQUIRE(cache.stats().misses == 2);
    CL_REQUIRE(cache.stats().hits == 0);

    // Touching a third distinct page exceeds the 2-page budget: page 0 (the
    // least recently used) is evicted, page 1 (touched more recently) stays.
    CL_REQUIRE(cache.read<std::uint8_t>(pageAddr(2)).has_value());
    CL_REQUIRE(cache.stats().misses == 3);

    CL_REQUIRE(cache.read<std::uint8_t>(pageAddr(1)).has_value()); // still cached
    CL_REQUIRE(cache.stats().hits == 1);
    CL_REQUIRE(cache.stats().misses == 3);

    CL_REQUIRE(cache.read<std::uint8_t>(pageAddr(0)).has_value()); // evicted -> re-fetched
    CL_REQUIRE(cache.stats().misses == 4);
}

// --- In-process generation-invalidation smoke test: with the strictest
// setting, maxGenerationLag=0, an in-place mutation is invisible to the
// cache until bumpGeneration() is called, then immediately visible. Explicit
// here because the default is 1 (see CachingTransport::Config). --------
void testGenerationInvalidationSmokeTest() {
    std::int64_t value = 1;
    InProcessTransport io;
    CachingTransport<InProcessTransport>::Config config;
    config.maxGenerationLag = 0;
    CachingTransport<InProcessTransport> cache(io, config);
    Address addr = addressOfPtr(&value);

    CL_REQUIRE(cache.read<std::int64_t>(addr).value() == 1);

    value = 2; // in-place mutation: same address, same size, only the value changes

    CL_REQUIRE(cache.read<std::int64_t>(addr).value() == 1); // stale cache hit, by design

    cache.bumpGeneration();
    CL_REQUIRE(cache.read<std::int64_t>(addr).value() == 2); // now visible
}

void testClearDropsCacheRegardlessOfGeneration() {
    std::int64_t value = 5;
    InProcessTransport io;
    CachingTransport<InProcessTransport> cache(io);
    Address addr = addressOfPtr(&value);

    CL_REQUIRE(cache.read<std::int64_t>(addr).value() == 5);
    CL_REQUIRE(cache.stats().misses == 1);

    cache.clear();

    CL_REQUIRE(cache.read<std::int64_t>(addr).value() == 5);
    CL_REQUIRE(cache.stats().misses == 2); // re-fetched: clear() dropped the entry outright
}

} // namespace

int main() {
    runTest("BasicReadThroughAndHitMiss", testBasicReadThroughAndHitMiss);
    runTest("PageBoundaryReadAssemblesAcrossPages", testPageBoundaryReadAssemblesAcrossPages);
    runTest("EvictionUnderPressure", testEvictionUnderPressure);
    runTest("GenerationInvalidationSmokeTest", testGenerationInvalidationSmokeTest);
    runTest("ClearDropsCacheRegardlessOfGeneration", testClearDropsCacheRegardlessOfGeneration);

    std::printf("\n%d passed, %d failed (assertions)\n", gPassCount, gFailCount);
    return gFailCount == 0 ? 0 : 1;
}
