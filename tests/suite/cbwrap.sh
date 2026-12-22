#!/bin/sh
# the cbwrap package binding (11_callbacks needs it)
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/cbwrap.sh
. "$(dirname "$0")/_prelude.sh"

# --- cbwrap package binding (fn-pointer params must map to rawptr) ---
# Same shape as the greeter: generate aside, copy over only on a change.
./vytobind examples/cbwrap/native/src/cbwrap.h --filter 'cb_*' > tests/tmp/cbwrap.vt || exit 1
cmp -s tests/tmp/cbwrap.vt examples/cbwrap/cbwrap.vt ||
    cp tests/tmp/cbwrap.vt examples/cbwrap/cbwrap.vt || exit 1
if cmp -s tests/cbwrap.vt.expected tests/tmp/cbwrap.vt; then
    echo "PASS vytobind_cbwrap"
else
    echo "FAIL vytobind_cbwrap"
    diff -u tests/cbwrap.vt.expected tests/tmp/cbwrap.vt | head -20
    fail=1
fi

exit $fail
