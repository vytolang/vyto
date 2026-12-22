#!/bin/sh
# vyto/geom, float semantics, vyto/math, vyto/geo, the Android manifest
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/math.sh
. "$(dirname "$0")/_prelude.sh"

# --- vyto/math/algebra: inverting a singular matrix panics. Grep-style
#     rather than a golden, because a panic aborts the process and truncates
#     stdout — same pattern as the mmap_guards checks below. ---
if ./vytoc run tests/fixtures/math_algebra.vt -- singular 2>&1 | grep -q "Matrix.inverted: singular matrix"; then
    echo "PASS math_algebra_singular"
else
    echo "FAIL math_algebra_singular (expected a singular-matrix panic)"
    fail=1
fi

exit $fail
