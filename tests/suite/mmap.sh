#!/bin/sh
# vyto/mmap
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/mmap.sh
. "$(dirname "$0")/_prelude.sh"

# --- vyto/mmap: mapping a file as a zero-copy byte[] view. The check that
#     matters most is a view outliving its Mapping -- the view retains it, so
#     the pages cannot be unmapped underneath. Also sub-views, windowed maps
#     (the offset the shim rounds down), read/write + msync, anonymous
#     mappings, and the LE/BE decoders ---
got=$(./vytoc run tests/fixtures/mmap_basics.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/mmap_basics.expected)" ]; then
    echo "PASS mmap_basics"
else
    echo "FAIL mmap_basics"
    echo "--- expected ---"; cat tests/fixtures/mmap_basics.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/mmap guards: a view is fixed-length and (over a read-only mapping)
#     unwritable. Grep-style rather than a golden, because a panic aborts the
#     process and truncates stdout. Without these the read-only cases would be
#     a bare SIGSEGV with no file, line or message. ---
# SEQUENTIAL, deliberately. Every case writes and then mmaps the SAME file,
# tests/tmp/mmap_g.bin (mmap_guards.vt:14), so two of them running at once
# truncate the mapping out from under each other — mmap_guard_store failed that
# way exactly once in a parallel run. The per-entry cache makes concurrent
# BUILDS safe; it says nothing about a fixture that shares a data file.
for c in push pop insert remove_at extend reserve clear; do
    if ./vytoc run tests/fixtures/mmap_guards.vt -- "$c" 2>&1 |
           grep -q "$c on a fixed-length array view"; then
        echo "PASS mmap_guard_$c"
    else
        echo "FAIL mmap_guard_$c (expected a fixed-length panic)"
        fail=1
    fi
done
for c in store compound fill reverse; do
    if ./vytoc run tests/fixtures/mmap_guards.vt -- "$c" 2>&1 |
           grep -q "write to a read-only array view"; then
        echo "PASS mmap_guard_$c"
    else
        echo "FAIL mmap_guard_$c (expected a read-only panic)"
        fail=1
    fi
done
for c in view_neg view_past; do
    if ./vytoc run tests/fixtures/mmap_guards.vt -- "$c" 2>&1 | grep -q "view out of bounds"; then
        echo "PASS mmap_guard_$c"
    else
        echo "FAIL mmap_guard_$c (expected a bounds panic)"
        fail=1
    fi
done
# ...and the operations a view IS allowed: in-place stores on a writable view,
# fill/reverse/sort, extending FROM a view, slicing one. A guard that also
# blocked these would be overreach.
if ./vytoc run tests/fixtures/mmap_guards.vt -- allowed 2>&1 | grep -q "no panic for allowed"; then
    echo "PASS mmap_guard_allowed"
else
    echo "FAIL mmap_guard_allowed (a permitted operation panicked)"
    fail=1
fi

exit $fail
