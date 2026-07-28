#pragma once

// Shared subprocess-launch/handshake plumbing for tests that attach to a
// genuinely foreign process (fixtures/foreign/). Split out so more than one
// target (the C++ toy_target, the optional Go toy_target) can reuse the
// same launch/parse/teardown logic and differ only in which executable
// they point at and what payload they expect back.

#include <windows.h>

#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#include "test_harness.hpp"

namespace heap_lens_test_support {

struct ChildProcess {
    PROCESS_INFORMATION procInfo{};
    HANDLE stdinWrite = nullptr;
    HANDLE stdoutRead = nullptr;

    ~ChildProcess() {
        if (stdinWrite) CloseHandle(stdinWrite);
        if (stdoutRead) CloseHandle(stdoutRead);
        if (procInfo.hThread) CloseHandle(procInfo.hThread);
        if (procInfo.hProcess) CloseHandle(procInfo.hProcess);
    }
};

inline ChildProcess launchForeignTarget(const std::string& exePath) {
    ChildProcess child;

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE stdoutWrite = nullptr;
    HANDLE stdinRead = nullptr;
    if (!CreatePipe(&child.stdoutRead, &stdoutWrite, &sa, 0)) {
        throw TestFailure{"CreatePipe (stdout) failed"};
    }
    SetHandleInformation(child.stdoutRead, HANDLE_FLAG_INHERIT, 0);

    if (!CreatePipe(&stdinRead, &child.stdinWrite, &sa, 0)) {
        throw TestFailure{"CreatePipe (stdin) failed"};
    }
    SetHandleInformation(child.stdinWrite, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA startInfo{};
    startInfo.cb = sizeof(startInfo);
    startInfo.hStdOutput = stdoutWrite;
    startInfo.hStdError = stdoutWrite;
    startInfo.hStdInput = stdinRead;
    startInfo.dwFlags |= STARTF_USESTDHANDLES;

    std::string cmdLine = "\"" + exePath + "\"";
    std::vector<char> mutableCmdLine(cmdLine.begin(), cmdLine.end());
    mutableCmdLine.push_back('\0');

    BOOL ok = CreateProcessA(nullptr, mutableCmdLine.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr,
                             &startInfo, &child.procInfo);
    CloseHandle(stdoutWrite);
    CloseHandle(stdinRead);
    if (!ok) {
        throw TestFailure{"CreateProcessA failed for " + exePath};
    }
    return child;
}

// Reads from the child's stdout pipe until "READY" has been seen,
// returning everything read up to (and including) that line.
inline std::string readUntilForeignTargetReady(HANDLE pipeRead) {
    std::string buffer;
    char chunk[256];
    while (buffer.find("READY") == std::string::npos) {
        DWORD bytesRead = 0;
        if (!ReadFile(pipeRead, chunk, sizeof(chunk) - 1, &bytesRead, nullptr) || bytesRead == 0) {
            throw TestFailure{"child process closed stdout before signaling READY"};
        }
        buffer.append(chunk, bytesRead);
    }
    return buffer;
}

struct ForeignTargetHandshake {
    DWORD pid = 0;
    std::uintptr_t rootAddr = 0;
    // Only emitted by fixtures/foreign/target_go_dynamic (see its main.go):
    // the address of a plain, in-place-mutable value used by the
    // CachingTransport generation-invalidation tests. 0 / nullopt-like for
    // targets that don't emit a MUTABLE_ADDR= line -- callers that need it
    // should assert it's nonzero themselves rather than this shared parser
    // requiring it universally.
    std::uintptr_t mutableAddr = 0;
};

inline ForeignTargetHandshake parseForeignTargetHandshake(const std::string& text) {
    ForeignTargetHandshake result;
    std::istringstream stream(text);
    std::string line;
    while (std::getline(stream, line)) {
        if (line.rfind("PID=", 0) == 0) {
            result.pid = static_cast<DWORD>(std::stoul(line.substr(4)));
        } else if (line.rfind("ROOT=0x", 0) == 0) {
            result.rootAddr = static_cast<std::uintptr_t>(std::stoull(line.substr(7), nullptr, 16));
        } else if (line.rfind("MUTABLE_ADDR=0x", 0) == 0) {
            result.mutableAddr = static_cast<std::uintptr_t>(std::stoull(line.substr(15), nullptr, 16));
        }
    }
    if (result.pid == 0 || result.rootAddr == 0) {
        throw TestFailure{"failed to parse PID/ROOT from child handshake: " + text};
    }
    return result;
}

// Sends a single command line (e.g. "mutate") to the child's stdin. The
// child's protocol reads and dispatches one line at a time (see
// fixtures/foreign/target_go_dynamic/main.go), so this can be called
// repeatedly before the final quitForeignTarget().
inline void sendLineToForeignTarget(ChildProcess& child, const std::string& line) {
    std::string withNewline = line + "\n";
    DWORD written = 0;
    WriteFile(child.stdinWrite, withNewline.data(), static_cast<DWORD>(withNewline.size()), &written, nullptr);
}

// Reads one '\n'-terminated line (line content only, no terminator) from
// the child's stdout pipe. Only safe to call when the harness knows the
// child is about to write exactly one line in response to a command it was
// just sent (true of the "mutate" -> "MUTATED" exchange) -- unlike
// readUntilForeignTargetReady, this does not scan for a sentinel across an
// arbitrary amount of buffered output.
inline std::string readLineFromForeignTarget(HANDLE pipeRead) {
    std::string buffer;
    char ch = 0;
    DWORD bytesRead = 0;
    while (ReadFile(pipeRead, &ch, 1, &bytesRead, nullptr) && bytesRead == 1) {
        if (ch == '\n') {
            break;
        }
        if (ch != '\r') {
            buffer.push_back(ch);
        }
    }
    return buffer;
}

inline void quitForeignTarget(ChildProcess& child) {
    sendLineToForeignTarget(child, "quit");
    WaitForSingleObject(child.procInfo.hProcess, 5000);
}

} // namespace heap_lens_test_support
