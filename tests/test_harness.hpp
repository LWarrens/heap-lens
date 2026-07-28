#pragma once

// Minimal hand-rolled test harness shared by every heap-lens test binary
// (no gtest/catch2 dependency - a small, standard-leaning surface is
// simpler than pulling in a framework for ~10 assertions per binary).

#include <cstdio>
#include <exception>
#include <functional>
#include <string>

#include "heap_lens/value.hpp"

namespace heap_lens_test_support {

struct TestFailure {
    std::string message;
};

inline int gPassCount = 0;
inline int gFailCount = 0;

inline void runTest(const std::string& name, const std::function<void()>& body) {
    std::printf("[ RUN      ] %s\n", name.c_str());
    try {
        body();
        std::printf("[       OK ] %s\n", name.c_str());
    } catch (const TestFailure& f) {
        ++gFailCount;
        std::printf("[  FAILED  ] %s -- %s\n", name.c_str(), f.message.c_str());
    } catch (const std::exception& e) {
        ++gFailCount;
        std::printf("[  FAILED  ] %s -- unexpected exception: %s\n", name.c_str(), e.what());
    }
}

// Take a raw `const char*` rather than `const std::string&`: passing a
// string literal to a `const std::string&` parameter binds it to a
// temporary, which (harmlessly, since we never touch the parameter after
// returning) trips GCC's conservative -Wdangling-reference heuristic on a
// reference-returning function. Avoiding the temporary sidesteps it.
inline const heap_lens::Value& memberOf(const heap_lens::Value& object, const char* name) {
    for (const auto& member : object.asObject()) {
        if (member.name == name) {
            return member.value;
        }
    }
    throw TestFailure{std::string("no member named '") + name + "'"};
}

inline bool hasMember(const heap_lens::Value& object, const char* name) {
    for (const auto& member : object.asObject()) {
        if (member.name == name) {
            return true;
        }
    }
    return false;
}

} // namespace heap_lens_test_support

#define CL_REQUIRE(cond)                                                                                \
    do {                                                                                                \
        if (!(cond)) {                                                                                  \
            throw ::heap_lens_test_support::TestFailure{std::string("REQUIRE failed: ") + #cond +       \
                                                          " at " + __FILE__ + ":" + std::to_string(__LINE__)}; \
        }                                                                                                \
        ++::heap_lens_test_support::gPassCount;                                                          \
    } while (0)
