#!/bin/sh
# a prebuilt .so is deployed next to the exe
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/prebuilt_so.sh
. "$(dirname "$0")/_prelude.sh"

# --- prebuilt .so deployment: exe must run from a copied-out directory ---
out=$(./vytoc build examples/09_prebuilt_so.vt) || fail=1
if [ -f "examples/.vyto-cache/09_prebuilt_so/libgreeter.so" ]; then
    echo "PASS so_deployed_next_to_exe"
else
    echo "FAIL so_deployed_next_to_exe"
    fail=1
fi

exit $fail
