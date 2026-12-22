# Sourced first by every tests/suite/*.sh. Not a case itself (the leading _
# keeps it out of the plan).
#
# Each topic file is one case of tests/run_tests.sh: the runner (tests/vytotest.c)
# runs it with the others in one pool, so a file must not depend on another
# having run first, nor write to a path another writes. Its own scratch belongs
# under $CASE_TMP (set by the runner; tests/tmp/case/<name> when run alone) or
# a tests/tmp path no other file uses.
#
# A file prints its own PASS/FAIL/SKIP lines and ends with `exit $fail`. The
# runner fails it on a FAIL line, a non-zero exit, a timeout, or printing no
# verdict at all.
set -u
cd "$(dirname "$0")/../.."
fail=0
mkdir -p tests/tmp
if [ -z "${CASE_TMP:-}" ]; then
    CASE_TMP="tests/tmp/case/$(basename "$0" .sh)"
    rm -rf "$CASE_TMP"; mkdir -p "$CASE_TMP"
    export CASE_TMP
fi
if [ ! -x ./vytoc ]; then
    echo "FAIL $(basename "$0" .sh) (./vytoc is not built: run make)"
    exit 1
fi
