// A standalone Go process holding the *same* known object graph as
// fixtures/foreign/target/toy_target.cpp, laid out in memory to match
// ToyTag/ToyIntLeaf/ToyStringLeaf/ToyNode/ToyListBox/ToyOpaque
// (fixtures/toy/include/heap_lens_fixtures/toy_types.hpp) byte-for-byte.
// This lets the *same* ForeignToyObjectModel/LiveProcessTransport reader
// decode a graph built by an entirely different language and runtime,
// unchanged -- proof that heap-lens's Transport/ObjectModel split is a real
// boundary, not one that happens to work only for C++-shaped memory.
//
// Go's garbage collector is non-moving (mark-and-sweep, no compaction), so
// once allocated these addresses are stable for the process's lifetime as
// long as something keeps the graph reachable -- see gRoot below. GC is
// also disabled outright as a belt-and-suspenders measure.
//
// Protocol (stdout, then blocks on stdin) -- identical to the C++ target:
//
//	PID=<decimal pid>
//	ROOT=0x<hex address of the root ToyNode>
//	READY
package main

import (
	"bufio"
	"fmt"
	"os"
	"runtime/debug"
	"unsafe"
)

type ToyTag uint32

const (
	TagIntLeaf ToyTag = iota
	TagStringLeaf
	TagNode
	TagListBox
	TagOpaque
)

// Field order and types mirror toy_types.hpp exactly; Go never reorders
// struct fields (same guarantee as C) and follows the same natural
// alignment rules on amd64, so these produce byte-identical layouts to
// their C++ counterparts. checkLayout() below verifies this at startup
// rather than assuming it silently.
type ToyIntLeaf struct {
	Tag   ToyTag
	Value int64
}

type ToyStringLeaf struct {
	Tag  ToyTag
	Text [64]byte
}

type ToyNode struct {
	Tag   ToyTag
	Left  unsafe.Pointer
	Right unsafe.Pointer
}

type ToyListBox struct {
	Tag   ToyTag
	Count uint32
	Items [8]unsafe.Pointer
}

type ToyOpaque struct {
	Tag            ToyTag
	InternalHandle uint64
}

// Package-level: keeps the whole graph permanently reachable so the GC
// (even if re-enabled) would never collect it.
var gRoot *ToyNode

func checkLayout() {
	type expectation struct {
		name string
		got  uintptr
		want uintptr
	}
	checks := []expectation{
		{"ToyIntLeaf", unsafe.Sizeof(ToyIntLeaf{}), 16},
		{"ToyStringLeaf", unsafe.Sizeof(ToyStringLeaf{}), 68},
		{"ToyNode", unsafe.Sizeof(ToyNode{}), 24},
		{"ToyListBox", unsafe.Sizeof(ToyListBox{}), 72},
		{"ToyOpaque", unsafe.Sizeof(ToyOpaque{}), 16},
	}
	for _, c := range checks {
		if c.got != c.want {
			fmt.Fprintf(os.Stderr, "LAYOUT MISMATCH: %s size=%d want=%d\n", c.name, c.got, c.want)
			os.Exit(1)
		}
	}
}

// root (Node)
//
//	|- left:  str (StringLeaf, "hello from foreign Go process")
//	`- right: mid (Node)
//	            |- left:  box (ListBox: [leaf1(42), leaf2(7)])
//	            `- right: opaque (Opaque)
func buildGraph() *ToyNode {
	leaf1 := &ToyIntLeaf{Tag: TagIntLeaf, Value: 42}
	leaf2 := &ToyIntLeaf{Tag: TagIntLeaf, Value: 7}

	box := &ToyListBox{Tag: TagListBox, Count: 2}
	box.Items[0] = unsafe.Pointer(leaf1)
	box.Items[1] = unsafe.Pointer(leaf2)

	opaque := &ToyOpaque{Tag: TagOpaque, InternalHandle: 0xDEADBEEF}

	mid := &ToyNode{Tag: TagNode}
	mid.Left = unsafe.Pointer(box)
	mid.Right = unsafe.Pointer(opaque)

	str := &ToyStringLeaf{Tag: TagStringLeaf}
	copy(str.Text[:], "hello from foreign Go process")

	root := &ToyNode{Tag: TagNode}
	root.Left = unsafe.Pointer(str)
	root.Right = unsafe.Pointer(mid)

	return root
}

func main() {
	debug.SetGCPercent(-1)
	checkLayout()

	gRoot = buildGraph()

	fmt.Printf("PID=%d\n", os.Getpid())
	fmt.Printf("ROOT=0x%x\n", uintptr(unsafe.Pointer(gRoot)))
	fmt.Printf("READY\n")
	os.Stdout.Sync()

	reader := bufio.NewReader(os.Stdin)
	_, _ = reader.ReadString('\n') // blocks until the harness writes "quit"
}
