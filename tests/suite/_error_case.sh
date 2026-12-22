#!/bin/sh
# _error_case.sh tests/errors/NAME.vt — one compile-error golden, a plan case.
#
# The build must fail with exactly status 1 (fatal()) and its first diagnostic,
# with the file:line prefix stripped, must equal NAME.expected-error. The status
# matters as much as the message: a crash in the checker (a signal), a hang, or
# a build that went through (0) can all print the right first line.
src="$1"
name=$(basename "$src" .vt)
expected="tests/errors/$name.expected-error"
log="${CASE_TMP:-tests/tmp}/build.log"
./vytoc build "$src" > "$log" 2>&1
rc=$?
got=$(sed -n '1p' "$log" | sed 's/^[^ ]*: error:/error:/')
if [ "$rc" -eq 1 ] && [ "$got" = "$(cat "$expected")" ]; then
    echo "PASS err_$name"
else
    echo "FAIL err_$name (vytoc build exited with status $rc; want 1)"
    echo "  expected: $(cat "$expected")"
    echo "  got:      $got"
    exit 1
fi
