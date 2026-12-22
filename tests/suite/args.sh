#!/bin/sh
# command-line args, non-ASCII paths, argv and environment
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/args.sh
. "$(dirname "$0")/_prelude.sh"

# --- command-line args: args() builtin sees what follows `--` ---
got=$(./vytoc run tests/fixtures/args_echo.vt -- alpha beta 2>&1)
if [ "$got" = "$(printf 'n=2\nalpha\nbeta')" ]; then
    echo "PASS args_builtin"
else
    echo "FAIL args_builtin (got: $got)"
    fail=1
fi

# --- non-ASCII paths, argv and environment ---
# Trivially true on Linux (the kernel takes bytes); kept here so the fixture
# and its golden cannot rot. Its real run is in run_tests_win.sh, where every
# one of these went through an ANSI-code-page API before.
rm -rf tests/tmp/ünï_*
got=$(VYTO_UNI_IN="Zöë日" ./vytoc run tests/fixtures/unicode_paths.vt -- "Zöë日" 2>&1)
if [ "$got" = "$(cat tests/fixtures/unicode_paths.expected)" ]; then
    echo "PASS unicode_paths"
else
    echo "FAIL unicode_paths"
    echo "$got" | grep -v ': true$'
    fail=1
fi
rm -rf tests/tmp/ünï_*

exit $fail
