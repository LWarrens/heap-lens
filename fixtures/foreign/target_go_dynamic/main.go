// A standalone Go process holding a small object graph, read by
// GoDynamicObjectModel via genuine Go runtime type introspection --
// no struct layout, field name, or offset is agreed on in advance between
// this program and the reader. The reader discovers everything from Go's
// own interface{}/reflect metadata at read time.
//
// This is why every field of Node, and every slice element, is typed
// interface{} rather than a concrete type: Go's type system is only
// self-describing at addresses holding a boxed interface{} value (a
// 2-word eface: {*abi.Type, data}). A field statically typed `string` or
// `*Node` carries no type tag of its own in memory -- its type is known
// only from its *parent* struct's compile-time field-type declaration
// via abi.StructField.Typ, which the reader would need external context
// to look up per field before visiting it. heap_lens::ObjectModel's
// typeName(addr) receives only a bare address, no such context, so it can
// only re-derive type from something self-describing sitting at that
// exact address -- hence interface{} everywhere a child could be.
//
// Protocol (stdout, then blocks on stdin) -- identical to the other
// foreign-process targets, plus one addition used only by the
// CachingTransport generation-invalidation tests (tests/test_caching_
// transport_go_dynamic_main.cpp): a MUTABLE_ADDR handshake line and a
// "mutate" stdin command that flips the value at that address in place
// (same address, same size, same shape -- only the payload changes), which
// is exactly the case a structural-freshness cache would miss and an
// explicit generation counter catches. gMutableValue is a plain
// package-level int64, not something boxed through interface{}/eface: it
// is deliberately independent of the Node graph below (whose small int64
// values may be sourced from Go's shared staticuint64s constant table and
// so are not safe to mutate in place) and needs no ObjectModel decoding to
// exercise the caching Transport layer directly.
//
//	PID=<decimal pid>
//	ROOT=0x<hex address of the boxed root interface{} (an eface)>
//	MUTABLE_ADDR=0x<hex address of a plain, in-place-mutable int64>
//	READY
//
// Stdin commands (one per line), read in a loop after READY:
//
//	mutate  -- sets the value at MUTABLE_ADDR to a new constant and
//	           replies "MUTATED" on stdout, then keeps looping.
//	quit    -- exits.
package main

import (
	"bufio"
	"fmt"
	"os"
	"runtime/debug"
	"strings"
	"unsafe"
)

// A plain package-level variable: fixed address for the process lifetime,
// large enough (>= 256) to not be backed by Go's shared small-integer
// staticuint64s table the way a literal like int64(2) boxed into an
// interface{} might be, so mutating it in place can never corrupt
// unrelated state.
var gMutableValue int64 = 100000

const gMutatedValue int64 = 222222

type Node struct {
	Label    interface{} // holds a string
	Value    interface{} // holds an int64
	Children interface{} // holds []interface{} or nil
}

// Keeps the whole graph permanently reachable so the GC (even if
// re-enabled) would never collect it; also the thing whose address is
// printed as ROOT.
var gRoot interface{}

// root (Node: Label="root", Value=1)
//
//	Children = [
//	  child-a (Node, Value=2, Children=nil),
//	  int64(42),
//	  "a leaf string",
//	  child-b (Node, Value=3, Children=[grandchild (Node, Value=4, Children=nil)]),
//	]
func buildGraph() *Node {
	grandchild := &Node{Label: "grandchild", Value: int64(4), Children: nil}
	childB := &Node{Label: "child-b", Value: int64(3), Children: []interface{}{grandchild}}
	childA := &Node{Label: "child-a", Value: int64(2), Children: nil}

	root := &Node{
		Label: "root",
		Value: int64(1),
		Children: []interface{}{
			childA,
			int64(42),
			"a leaf string",
			childB,
		},
	}
	return root
}

func main() {
	debug.SetGCPercent(-1)

	gRoot = buildGraph()

	fmt.Printf("PID=%d\n", os.Getpid())
	fmt.Printf("ROOT=0x%x\n", uintptr(unsafe.Pointer(&gRoot)))
	fmt.Printf("MUTABLE_ADDR=0x%x\n", uintptr(unsafe.Pointer(&gMutableValue)))
	fmt.Printf("READY\n")
	os.Stdout.Sync()

	reader := bufio.NewReader(os.Stdin)
	for {
		line, err := reader.ReadString('\n')
		line = strings.TrimSpace(line)
		switch line {
		case "mutate":
			gMutableValue = gMutatedValue
			fmt.Printf("MUTATED\n")
			os.Stdout.Sync()
		case "quit":
			return
		}
		if err != nil {
			return
		}
	}
}
