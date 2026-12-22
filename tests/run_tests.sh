#!/bin/sh
# The Vyto test suite (make test).
#
# Writes a PLAN of every case and hands it to tests/vytotest.c, which runs the
# cases in one pool and scores each strictly; read its header for the rules. A
# case is one of:
#
#   examples/NN_name.vt     its output must equal NN_name.expected, exit 0
#   tests/errors/NAME.vt    must fail to build, status 1, with that message
#   tests/ui/*.vt           headless UI goldens (charts and mobile included)
#   tests/suite/TOPIC.sh    everything else, one file per topic, each printing
#                           its own PASS/FAIL lines
#
# Arguments go to the runner, so while iterating:
#
#   sh tests/run_tests.sh --only 'regex*'      matching cases (and their needs)
#   sh tests/run_tests.sh --list               every case, with its last time
#   sh tests/suite/regex.sh                    one topic file, without the runner
#
# VYTO_TEST_JOBS sets the pool size (default: CPU count) and VYTO_TEST_TIMEOUT
# the per-case limit (default 300 s). A failing case's output is kept under
# tests/tmp/got/ and its scratch under tests/tmp/case/.
set -u
cd "$(dirname "$0")/.."
mkdir -p tests/tmp

# Stamped first so suite_left_sources_alone (the last check) can tell whether
# this run moved the mtime of anything a cache decision reads.
src_stamp=tests/tmp/.suite-start
touch "$src_stamp"

# The runner, rebuilt when its source differs from the copy it was built from
# (by content: an mtime test can miss an edit made in the same second).
rt=tests/tmp/vytotest
if [ ! -x "$rt" ] || ! cmp -s tests/vytotest.c "$rt.c"; then
    cc -std=c99 -O2 -o "$rt.new" tests/vytotest.c && mv "$rt.new" "$rt" &&
        cp tests/vytotest.c "$rt.c" || { echo "FATAL: cannot build $rt"; exit 1; }
fi

plan=tests/tmp/plan
{
    echo "case runner -- sh tests/suite/runner.sh"

    # The 18 hardware examples (51-69) have no golden: asserting on them needs a
    # device, and several block waiting for one. They are reported, not run.
    for src in examples/[0-9]*.vt; do
        name=$(basename "$src" .vt)
        [ -f "examples/$name.expected" ] || continue
        needs=""
        grep -q '"greeter' "$src" && needs=" needs=greeter"
        grep -q '"cbwrap' "$src" && needs=" needs=cbwrap"
        echo "case $name golden=examples/$name.expected section=examples$needs -- ./vytoc run $src"
    done

    for src in tests/errors/*.vt; do
        name=$(basename "$src" .vt)
        [ -f "tests/errors/$name.expected-error" ] || continue
        echo "case err_$name section=errors -- sh tests/suite/_error_case.sh $src"
    done

    # Headless UI goldens: scripted events in, widget state out.
    for src in tests/ui/[0-9]*.vt; do
        name=$(basename "$src" .vt)
        echo "case ui_$name golden=tests/ui/$name.expected section=ui --" \
             "env VS_HEADLESS=1 VS_EVENTS=tests/ui/$name.events ./vytoc run $src"
    done
    for name in textarea menu gallery scale spring disabled motion layout_anim transition \
                dark_theme ripple; do
        echo "case ui_$name golden=tests/ui/$name.expected section=ui --" \
             "env VS_HEADLESS=1 VS_EVENTS=tests/ui/$name.events ./vytoc run tests/ui/$name.vt"
    done
    # Render snapshots assert on a hash of the pixels. Every run also writes
    # the frames as PPMs into the case's scratch, which is kept only when the
    # case fails: a hash says a frame moved, the PPMs show how.
    for src in tests/ui/snap_*.vt; do
        [ -e "$src" ] || continue
        name=$(basename "$src" .vt)
        echo "case ui_$name golden=tests/ui/$name.expected section=ui --" \
             "env VS_HEADLESS=1 VS_EVENTS=tests/ui/$name.events VYTO_SNAP_DIR=\$CASE_TMP" \
             "./vytoc run $src"
    done

    # Declarative cases, already in plan form (fixture goldens).
    cat tests/suite/*.plan

    for f in tests/suite/[a-z]*.sh; do
        name=$(basename "$f" .sh)
        [ "$name" = runner ] && continue
        keys=""
        case "$name" in prebuilt_so) keys=" needs=greeter" ;; esac
        echo "case $name$keys -- sh $f"
    done
} > "$plan"

if [ $# -eq 0 ]; then   # a full run reports what it does not run
    for src in examples/[0-9]*.vt; do
        name=$(basename "$src" .vt)
        [ -f "examples/$name.expected" ] || echo "SKIP $name (no .expected)"
    done
fi

"$rt" "$@" "$plan"
rc=$?
[ "$rc" -eq 130 ] && exit 130

# --- the suite must not write to its own inputs ---
#
# A test that writes under src, lib or runtime is editing the thing under test,
# and does it silently: everything still passes. The vsurf binding check did
# exactly that for months, rewriting lib/vyto/surface/vsurf.vt on every run —
# which, while a cache guard keyed on lib/ mtimes existed, also made every run
# start the UI section cold. Anything a test needs to generate belongs in
# tests/tmp.
#
# Editing a source file while the suite runs trips this too; the message says
# so rather than pretending to know which happened.
touched=$(find src lib runtime vytoc -name .vyto-cache -prune -o \
               -newer "$src_stamp" -type f -print 2>/dev/null | head -10)
if [ -z "$touched" ]; then
    echo "PASS suite_left_sources_alone"
else
    echo "FAIL suite_left_sources_alone (written during the run — by a test, or by"
    echo "  an edit made meanwhile; a test must write to tests/tmp instead):"
    printf '%s\n' "$touched" | sed 's/^/    /'
    rc=1
fi
exit $rc
