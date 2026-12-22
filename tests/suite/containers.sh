#!/bin/sh
# vyto/ds, switch, vyto/coll, vyto/hash, generics across modules
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/containers.sh
. "$(dirname "$0")/_prelude.sh"

# --- vyto/ds: 200 checks over the nine index structures. Trie's flat
#     first-child/next-sibling layout and longest_prefix, Dsu over a 1000-long
#     chain, Fenwick build()==repeated add() and lower_bound, SegTree with a
#     deliberately non-commutative combine, Bloom's no-false-negative
#     guarantee, SkipList over 300 elements with 150 removals, SkipMap's
#     ceiling/floor across a hole left by a removal, Graph where
#     Dijkstra must beat BFS, and IntervalTree's half-open boundaries ---
got=$(./vytoc run tests/fixtures/ds_structures.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/ds_structures.expected)" ]; then
    echo "PASS ds_structures"
else
    echo "FAIL ds_structures"
    echo "--- expected ---"; cat tests/fixtures/ds_structures.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- switch: int subjects (a real C jump table) and string subjects (a
#     vt_str_eq chain), multi-value arms, default written anywhere, and above
#     all `break` inside an arm inside a loop — C binds that to the switch,
#     Vyto binds it to the loop, so the emitter turns it into a goto. Also a
#     switch inside a generic, which guards the arm deep-clone ---
got=$(./vytoc run tests/fixtures/switch_stmt.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/switch_stmt.expected)" ]; then
    echo "PASS switch_stmt"
else
    echo "FAIL switch_stmt"
    echo "--- expected ---"; cat tests/fixtures/switch_stmt.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/coll: 145 checks over the eight containers. The ones that matter are
#     HashMap/HashSet deletion (backward shift, verified by removing half a
#     table and then checking every key, and again with every key colliding),
#     Deque ring wrap, RingBuffer's drop accounting, LRU eviction order under
#     churn, and Slab generations refusing to revive a stale handle ---
got=$(./vytoc run tests/fixtures/coll_containers.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/coll_containers.expected)" ]; then
    echo "PASS coll_containers"
else
    echo "FAIL coll_containers"
    echo "--- expected ---"; cat tests/fixtures/coll_containers.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- for-in over a user container (a class with len()/at(i)): the release
#     paths (break, continue, return), len() being re-read each iteration so a
#     container that grows or shrinks in the body stays correct, virtual at(),
#     inherited len/at, and a generic container holding refs ---
got=$(./vytoc run tests/fixtures/forin_container.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/forin_container.expected)" ]; then
    echo "PASS forin_container"
else
    echo "FAIL forin_container"
    echo "--- expected ---"; cat tests/fixtures/forin_container.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/hash: 87 known-answer checks against other people's numbers —
#     FNV-1a and CRC-32/32C published vectors, xxHash64 reference values, all
#     sixteen SipHash-2-4 vectors from the paper, plus the properties the table
#     helpers promise (non-negative, deterministic, scattering) ---
got=$(./vytoc run tests/fixtures/hash_vectors.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/hash_vectors.expected)" ]; then
    echo "PASS hash_vectors"
else
    echo "FAIL hash_vectors"
    echo "--- expected ---"; cat tests/fixtures/hash_vectors.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- generics across modules: a generic declared in one module, instantiated
#     in another with the *caller's* own class. The instance is emitted into
#     the declaring module, which forward-declares the foreign class in its
#     header and includes the caller's header from its .c. Covers generic
#     classes, two type arguments, a subclass, an array-of-T field, and a
#     generic fn taking T by value. ---
got=$(./vytoc run tests/fixtures/generic_cross_class.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/generic_cross_class.expected)" ]; then
    echo "PASS generic_cross_class"
else
    echo "FAIL generic_cross_class"
    echo "--- expected ---"; cat tests/fixtures/generic_cross_class.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- generics across modules: holding another module's generic *struct*
#     instance as a by-value field. emit_one_struct used to recurse into any
#     struct with a generic_origin regardless of owning module, emitting a
#     second copy of the body and failing the C compile. ---
got=$(./vytoc run tests/fixtures/generic_cross_struct_field.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/generic_cross_struct_field.expected)" ]; then
    echo "PASS generic_cross_struct_field"
else
    echo "FAIL generic_cross_struct_field"
    echo "--- expected ---"; cat tests/fixtures/generic_cross_struct_field.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

exit $fail
