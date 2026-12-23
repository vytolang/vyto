#!/bin/sh
# vyto/net/uring: io_uring rings, direct descriptors, provided buffers.
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/uring.sh
. "$(dirname "$0")/_prelude.sh"

# The fixture plays both ends of a TCP connection in one process and prints
# its own PASS/FAIL lines. Where io_uring is unavailable (not Linux, too old,
# kernel.io_uring_disabled, or a container's seccomp profile) it prints SKIP:
# the package reports that through ok()/error() rather than failing.
out=$(./vytoc run tests/fixtures/uring_echo.vt 2>&1)
rc=$?
echo "$out" | grep -E '^(PASS|FAIL|SKIP) '
if [ $rc -ne 0 ]; then
    echo "FAIL uring_fixture (exit $rc)"
    echo "$out" | tail -5
    fail=1
elif ! echo "$out" | grep -qE '^(PASS|SKIP) '; then
    echo "FAIL uring_fixture (no verdict)"
    fail=1
fi
echo "$out" | grep -q '^FAIL ' && fail=1

exit $fail
