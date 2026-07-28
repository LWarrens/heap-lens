// A standalone process whose only job is to exist and hold a small, known
// heap_lens_fixtures::Toy* object graph, so a *different* process can read
// it via LiveProcessTransport. Everything allocated here is deliberately
// leaked (never freed) -- this process's whole lifetime is "sit still and
// be read," and the OS reclaims everything on exit.
//
// Protocol (stdout, then blocks on stdin):
//   PID=<decimal pid>
//   ROOT=0x<hex address of the root ToyNode>
//   READY
// Exits after reading a single line from stdin (the harness writes "quit").

#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>

#include <windows.h>

#include "heap_lens_fixtures/toy_types.hpp"

using namespace heap_lens_fixtures;

namespace {

// root (Node)
//  |- left:  str   (StringLeaf, "hello from foreign process")
//  `- right: mid   (Node)
//              |- left:  box (ListBox: [leaf1(42), leaf2(7)])
//              `- right: opaque (Opaque)
ToyNode* buildGraph() {
    auto* leaf1 = new ToyIntLeaf{ToyTag::IntLeaf, 42};
    auto* leaf2 = new ToyIntLeaf{ToyTag::IntLeaf, 7};

    auto* box = new ToyListBox{};
    box->tag = ToyTag::ListBox;
    box->count = 2;
    box->items[0] = leaf1;
    box->items[1] = leaf2;

    auto* opaque = new ToyOpaque{ToyTag::Opaque, 0xDEADBEEFu};

    auto* mid = new ToyNode{};
    mid->tag = ToyTag::Node;
    mid->left = box;
    mid->right = opaque;

    auto* str = new ToyStringLeaf{};
    str->tag = ToyTag::StringLeaf;
    std::strncpy(str->text, "hello from foreign process", kToyStringCapacity - 1);

    auto* root = new ToyNode{};
    root->tag = ToyTag::Node;
    root->left = str;
    root->right = mid;

    return root;
}

} // namespace

int main() {
    ToyNode* root = buildGraph();

    std::printf("PID=%lu\n", static_cast<unsigned long>(GetCurrentProcessId()));
    std::printf("ROOT=0x%llx\n", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(root)));
    std::printf("READY\n");
    std::fflush(stdout);

    std::string line;
    std::getline(std::cin, line); // blocks until the harness writes "quit"
    return 0;
}
