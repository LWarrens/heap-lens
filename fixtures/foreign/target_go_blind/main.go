// Command target_go_blind is a standalone fixture process used to exercise a
// foreign (external, attach-based) Go heap reader against a hand-built object
// graph. Every field/element the reader is expected to be able to visit is
// declared as `interface{}` (a boxed empty interface), since that is the only
// place Go's runtime type metadata is self-describing at an arbitrary memory
// address. This file was written without reference to the reader's
// implementation - only to the wire protocol it expects on stdout/stdin.
//
// ============================================================================
// EXACT GRAPH SHAPE (authoritative - write assertions against this text)
// ============================================================================
//
// Struct types (all fields are `interface{}`, listed in declaration order):
//
//   type Depot struct {
//       Name    interface{} // string
//       Region  interface{} // string
//       Fleet   interface{} // []interface{}
//       Manager interface{} // *Employee
//   }
//
//   type Vehicle struct {
//       VIN         interface{} // string
//       Mileage     interface{} // int64
//       LastService interface{} // *ServiceRecord, or nil
//   }
//
//   type Employee struct {
//       Name  interface{} // string
//       Badge interface{} // int64
//   }
//
//   type ServiceRecord struct {
//       Description interface{} // string
//       Cost        interface{} // int64
//       Technician  interface{} // *Employee
//   }
//
// Root:
//   The package-level `var root interface{}` holds a `*Depot` pointing at the
//   single Depot instance described below (call it "HQ" for reference - the
//   name is not stored anywhere in the graph itself).
//
// Instances and their exact field values:
//
//   Depot "HQ" (this is *the* root object, i.e. root's dynamic value is
//   &HQ, boxed as interface{}):
//       Name:    "Harborview Depot"
//       Region:  "Pacific Northwest"
//       Fleet:   a []interface{} of length 4:
//                  [0] = *Vehicle -> Vehicle "A" (see below)
//                  [1] = *Vehicle -> Vehicle "B" (see below)
//                  [2] = int64(37)
//                  [3] = "awaiting inspection"
//       Manager: *Employee -> Employee "Manager" (see below)
//
//   Employee "Manager":
//       Name:  "Priya Nandakumar"
//       Badge: int64(1042)
//
//   Vehicle "A":
//       VIN:         "1HGCM82633A004352"
//       Mileage:     int64(88213)
//       LastService: *ServiceRecord -> ServiceRecord "A" (see below)
//
//   Vehicle "B":
//       VIN:         "JH4KA7561PC008269"
//       Mileage:     int64(152087)
//       LastService: nil   <-- explicit nil interface{} value
//
//   ServiceRecord "A":
//       Description: "Brake pad replacement"
//       Cost:        int64(340)
//       Technician:  *Employee -> Employee "Tech" (see below)
//
//   Employee "Tech":
//       Name:  "Marcus Webb"
//       Badge: int64(2077)
//
// Nesting depth check (root -> ... -> deepest leaf):
//   root (Depot "HQ")
//     -> Fleet[0] (Vehicle "A")
//        -> LastService (ServiceRecord "A")
//           -> Technician (Employee "Tech")
//   That is 4 levels of struct nesting from the root, satisfying the
//   "at least 3 levels of nesting" requirement.
//
// Slice mix check: Fleet ([]interface{}, len 4) contains two *Vehicle struct
// pointers, one bare int64, and one bare string - a mix of kinds as required.
//
// Nil check: Vehicle "B".LastService is an explicit nil interface{} value,
// reachable via root -> Fleet[1] -> LastService.
//
// >2-field struct check: Depot has 4 fields; ServiceRecord and Vehicle each
// have 3 fields.
//
// ============================================================================
package main

import (
	"bufio"
	"fmt"
	"os"
	"runtime/debug"
	"unsafe"
)

// Depot models a vehicle depot: a named facility in some region, holding a
// fleet (a mixed-content manifest, not just vehicles) and managed by an
// employee.
type Depot struct {
	Name    interface{} // string
	Region  interface{} // string
	Fleet   interface{} // []interface{}
	Manager interface{} // *Employee
}

// Vehicle models a single vehicle tracked at a depot.
type Vehicle struct {
	VIN         interface{} // string
	Mileage     interface{} // int64
	LastService interface{} // *ServiceRecord, or nil if never serviced
}

// Employee models a person (manager or technician) associated with the depot.
type Employee struct {
	Name  interface{} // string
	Badge interface{} // int64
}

// ServiceRecord models the most recent maintenance event for a vehicle.
type ServiceRecord struct {
	Description interface{} // string
	Cost        interface{} // int64
	Technician  interface{} // *Employee
}

// root holds the entire object graph via a package-level var so the garbage
// collector can never collect it out from under an attaching reader. Its
// static type is interface{} (empty interface) so that the reader can
// recover the dynamic type (*Depot) directly from the runtime type metadata
// stored alongside the boxed value.
var root interface{}

func buildGraph() {
	techEmployee := &Employee{
		Name:  "Marcus Webb",
		Badge: int64(2077),
	}

	serviceA := &ServiceRecord{
		Description: "Brake pad replacement",
		Cost:        int64(340),
		Technician:  techEmployee,
	}

	vehicleA := &Vehicle{
		VIN:         "1HGCM82633A004352",
		Mileage:     int64(88213),
		LastService: serviceA,
	}

	vehicleB := &Vehicle{
		VIN:         "JH4KA7561PC008269",
		Mileage:     int64(152087),
		LastService: nil, // explicit nil interface{}
	}

	managerEmployee := &Employee{
		Name:  "Priya Nandakumar",
		Badge: int64(1042),
	}

	fleet := []interface{}{
		vehicleA,
		vehicleB,
		int64(37),
		"awaiting inspection",
	}

	hq := &Depot{
		Name:    "Harborview Depot",
		Region:  "Pacific Northwest",
		Fleet:   fleet,
		Manager: managerEmployee,
	}

	root = hq
}

func main() {
	// Freeze the heap: no GC while the reader is attached and walking it.
	debug.SetGCPercent(-1)

	buildGraph()

	fmt.Printf("PID=%d\n", os.Getpid())
	fmt.Printf("ROOT=0x%x\n", uintptr(unsafe.Pointer(&root)))
	fmt.Println("READY")
	os.Stdout.Sync()

	reader := bufio.NewReader(os.Stdin)
	_, _ = reader.ReadString('\n')
}
