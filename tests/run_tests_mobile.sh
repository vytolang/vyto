#!/bin/sh
# The vyto/mobile/android widget goldens, split out of the main suite.
#
#     make test-mobile
#
# Headless, scripted events, no toolchain — these run anywhere the host suite
# runs. Not to be confused with tests/run_tests_android.sh, which needs an NDK
# and an SDK and checks that the port *builds*; this checks that the widgets
# *behave*.
#
# Split out for the same reason as the charts: vyto/mobile/android/ui is a leaf
# that nothing else imports, so these cannot be broken by a change anywhere
# else in the toolkit. (They were also expensive while each entry compiled its
# own copy of the ui stack; module objects are shared by content now.)
#
# Deliberately NOT moved: 53_dragscroll and 54_dragscroll_nested. They import
# only vyto/ui and exercise Widget.on_drag's walk up the parent chain, which is
# core toolkit behaviour that desktop apps rely on too. They belong in the run
# that guards core.vt.
#
# Run this before touching lib/vyto/mobile/android/ui.vt, and before a release.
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
d=$(par_begin uimobile)
: > "$d/.queue"
for src in tests/ui/*_mobile_*.vt; do
    [ -f "$src" ] || continue
    basename "$src" .vt >> "$d/.queue"
done
par_run uimobile <<'WORKER'
#!/bin/sh
. tests/lib_par.sh
name="$1"
golden_check "ui_$name" "tests/ui/$name.expected" uimobile -- \
    env VS_HEADLESS=1 VS_EVENTS="tests/ui/$name.events" ./vytoc run "tests/ui/$name.vt" \
    > "tests/tmp/par_uimobile/$name"
WORKER
par_finish uimobile

exit $fail
