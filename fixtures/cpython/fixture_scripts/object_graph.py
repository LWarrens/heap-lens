"""Known object graph for heap-lens's CPython 3.13 ObjectModel tests.

Executed once by the C++ test binary (via PyInterpreter::execModuleFromFile);
every name below is a root the tests read directly off this module's
__dict__ and pass into Engine::expand(). Nothing here is randomized or
timing-dependent -- the whole point is a fixed, known shape to assert
against, mirroring fixtures/toy/'s hand-built C structs but through a real
interpreter's real objects.
"""

import sys


class Node:
    def __init__(self, left=None, right=None):
        self.left = left
        self.right = right


class Point:
    def __init__(self, x, y, z):
        self.x = x
        self.y = y
        self.z = z


class Slotted:
    __slots__ = ("x",)

    def __init__(self, x):
        self.x = x


def sample_function():
    pass


# --- DAG sharing: two parents point at the same child. ----------------------
_shared = Node(left=42)
dag_a = Node(left=_shared)
dag_b = Node(left=_shared)
dag_root = Node(left=dag_a, right=dag_b)

# --- Genuine reference cycle: c.left = d, d.left = c. ------------------------
_c = Node()
_d = Node()
_c.left = _d
_d.left = _c
cycle_root = Node(left=_c)

# --- Depth limit with a custom low budget, plus a primitive sitting exactly
# at the boundary (must still resolve -- primitives decode before the depth
# check fires). Mirrors test_main.cpp's testDepthLimitAndPrimitiveBeforeDepthCheck
# shape: root (depth 1) -> mid (depth 2) -> {left: int leaf (depth 3),
# right: deep node (depth 3)}. ------------------------------------------------
_deep_at_boundary = Node()
_mid = Node(left=99, right=_deep_at_boundary)
depth_root = Node(left=_mid)

# --- A 40-deep chain, walked against the *default* depth limit (32). --------
_node = None
for _ in range(40):
    _node = Node(left=_node)
deep_chain_root = _node

# --- Opaque short-circuits: a function and a module reference. --------------
opaque_fn_root = Node(left=sample_function)
opaque_module_root = Node(left=sys)

# --- Collections: a list and a dict (string keys recurse as their own
# String-valued nodes). -------------------------------------------------------
collection_root = Node(left=[1, 2, 3], right={"a": 1, "b": 2})

# --- Generic object expansion beyond the left/right shape. ------------------
custom_attrs_root = Point(1, 2, 3)

# --- A __slots__-only class: no __dict__, must degrade to an unexpanded
# reference rather than crashing or vanishing. --------------------------------
slotted_root = Node(left=Slotted(5))

# --- Policy-hook coverage (mirrors test_main.cpp's testPolicyHooks). --------
policy_root = Node(left=7, right=8)
policy_list_root = Node(left=[5])
