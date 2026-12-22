#!/bin/sh
# The vyto/ui/chart golden tests, split out of the main suite.
#
#     make test-charts
#
# 21 of the UI cases are charts. They were split out when every entry file
# compiled its own copy of the toolkit (~7 s each from cold); module objects are
# content-keyed and shared now, so each case compiles only its own entry module.
#
# They are also the least likely thing to be broken by a change to anything
# else: chart.vt is a leaf, nothing else in the toolkit imports it. Splitting
# them out keeps `make test` a tolerable inner-loop check while leaving the
# coverage intact and one command away.
#
# Run this before touching lib/vyto/ui/chart.vt, and before a release.
set -u
cd "$(dirname "$0")/.."
fail=0

if [ ! -x ./vytoc ]; then
    echo "FATAL: ./vytoc not built — run 'make' first"
    exit 1
fi

# No cache wipe here any more: module objects are content-keyed (src/main.c),
# so a stale one cannot be served, and the old stamp-based wipe only forced a
# cold build of the whole toolkit.

# Parallel, like the UI section of tests/run_tests.sh: each case has its own
# entry-file cache and its own .events/.expected, so workers share nothing.
# These used to run one at a time, which made them the slowest runner per case.
mkdir -p tests/tmp
. tests/lib_par.sh
d=$(par_begin uichart)
: > "$d/.queue"
for src in tests/ui/*_chart_*.vt; do
    [ -f "$src" ] || continue
    basename "$src" .vt >> "$d/.queue"
done
par_run uichart <<'WORKER'
#!/bin/sh
. tests/lib_par.sh
name="$1"
golden_check "ui_$name" "tests/ui/$name.expected" uichart -- \
    env VS_HEADLESS=1 VS_EVENTS="tests/ui/$name.events" ./vytoc run "tests/ui/$name.vt" \
    > "tests/tmp/par_uichart/$name"
WORKER
par_finish uichart

exit $fail
