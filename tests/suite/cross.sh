#!/bin/sh
# cross-compile driver logic, host cc standing in as the cross compiler
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/cross.sh
. "$(dirname "$0")/_prelude.sh"

# --- cross-compile driver logic (host cc standing in as the cross compiler) ---
rm -rf examples/.vyto-cache/01_hello/linux-x64
if ./vytoc build examples/01_hello.vt --target linux-x64 --cc cc >/dev/null &&
   [ -x examples/.vyto-cache/01_hello/linux-x64/01_hello ] &&
   [ "$(examples/.vyto-cache/01_hello/linux-x64/01_hello | head -1)" = "hello, vyto" ]; then
    echo "PASS cross_target_cache"
else
    echo "FAIL cross_target_cache"
    fail=1
fi
if ./vytoc run examples/01_hello.vt --target linux-arm64 2>&1 | grep -q "copy the binary"; then
    echo "PASS cross_run_refused"
else
    echo "FAIL cross_run_refused"
    fail=1
fi

exit $fail
