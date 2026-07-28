#pragma once

// A genuinely foreign-process Transport: reads *another live process's*
// memory via ReadProcessMemory. A production transport would more likely
// use NtReadVirtualMemory directly with a page cache (one syscall per
// burst of nearby reads) -- this fixture doesn't need that performance,
// only correctness, so the simpler documented Win32 primitive is enough to
// prove the Transport axis holds for a real cross-process read, not just
// the in-process memcpy fixtures/toy/ uses.

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "heap_lens/address.hpp"

namespace heap_lens_fixtures {

class LiveProcessTransport {
public:
    explicit LiveProcessTransport(HANDLE processHandle) : process_(processHandle) {}

    template <typename T>
    std::optional<T> read(heap_lens::Address addr) const {
        T value{};
        SIZE_T bytesRead = 0;
        const auto remoteAddr = reinterpret_cast<LPCVOID>(static_cast<std::uintptr_t>(addr));
        if (!ReadProcessMemory(process_, remoteAddr, &value, sizeof(T), &bytesRead) || bytesRead != sizeof(T)) {
            return std::nullopt;
        }
        return value;
    }

    std::optional<std::vector<std::byte>> readBytes(heap_lens::Address addr, std::size_t n) const {
        std::vector<std::byte> buf(n);
        SIZE_T bytesRead = 0;
        const auto remoteAddr = reinterpret_cast<LPCVOID>(static_cast<std::uintptr_t>(addr));
        if (!ReadProcessMemory(process_, remoteAddr, buf.data(), n, &bytesRead) || bytesRead != n) {
            return std::nullopt;
        }
        return buf;
    }

private:
    HANDLE process_;
};

} // namespace heap_lens_fixtures
