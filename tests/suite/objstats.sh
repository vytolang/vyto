#!/bin/sh
# per-type object counts in every build mode
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/objstats.sh
. "$(dirname "$0")/_prelude.sh"

# --- objstats: per-type object counts, debug always, release with --objstats ---
# The fixture leaks one Left<->Right cycle and frees 100 strings. The exit
# report must list exactly Left and Right: a missing free hook would add the
# strings, a missing alloc hook would drop the cycle. A plain --release build
# compiles the counting out and must stay silent even when asked; --release
# --objstats keeps it (its objects carry an _os suffix, so the three builds
# share one cache dir without mixing). SIGUSR1 prints the table mid-run.
os_dir=tests/tmp/objstats
rm -rf "$os_dir" tests/fixtures/objstats/.vyto-cache/cycle
mkdir -p "$os_dir"
os_rows() {   # the type names of a report's rows, sorted, one line
    awk '/^  [^ ]/ && $1 != "type" && $1 != "total" {print $1}' "$1" | sort | tr '\n' ' '
}
os_ok=1
os_why=""
./vytoc build tests/fixtures/objstats/cycle.vt -o "$os_dir/dbg" >/dev/null 2>&1 &&
./vytoc build tests/fixtures/objstats/cycle.vt --release -o "$os_dir/rel" >/dev/null 2>&1 &&
./vytoc build tests/fixtures/objstats/cycle.vt --release --objstats -o "$os_dir/relos" >/dev/null 2>&1 ||
    { os_ok=0; os_why="build failed"; }
if [ $os_ok = 1 ]; then
    for v in dbg rel relos; do
        VYTO_OBJSTATS=exit "$os_dir/$v" >"$os_dir/$v.out" 2>"$os_dir/$v.err"
        "$os_dir/$v" >/dev/null 2>"$os_dir/$v.quiet"
    done
    [ "$(cat "$os_dir/dbg.out")" = "counting true" ] || { os_ok=0; os_why="$os_why debug not counting;"; }
    [ "$(os_rows "$os_dir/dbg.err")" = "Left Right " ] || { os_ok=0; os_why="$os_why debug exit rows: $(os_rows "$os_dir/dbg.err");"; }
    grep -Eq '^  Left +1 +1 +0$' "$os_dir/dbg.err" || { os_ok=0; os_why="$os_why Left row wrong;"; }
    [ "$(cat "$os_dir/rel.out")" = "counting false" ] || { os_ok=0; os_why="$os_why plain release counting;"; }
    [ -s "$os_dir/rel.err" ] && { os_ok=0; os_why="$os_why plain release printed a report;"; }
    [ "$(cat "$os_dir/relos.out")" = "counting true" ] || { os_ok=0; os_why="$os_why --objstats not counting;"; }
    [ "$(os_rows "$os_dir/relos.err")" = "Left Right " ] || { os_ok=0; os_why="$os_why --objstats exit rows;"; }
    for v in dbg rel relos; do
        [ -s "$os_dir/$v.quiet" ] && { os_ok=0; os_why="$os_why $v printed without VYTO_OBJSTATS;"; }
    done
    "$os_dir/dbg" wait "$os_dir/go" >/dev/null 2>"$os_dir/usr1.err" &
    os_pid=$!
    for _ in $(seq 1 500); do [ -e "$os_dir/go.ready" ] && break; sleep 0.02; done
    kill -USR1 $os_pid 2>/dev/null
    # release it once the table is out (stderr is unbuffered), not after a
    # guess: a loaded machine could let it see "go" and exit first
    for _ in $(seq 1 200); do grep -Eq '^  Left +1 +1 +0$' "$os_dir/usr1.err" && break; sleep 0.05; done
    touch "$os_dir/go"
    wait $os_pid || { os_ok=0; os_why="$os_why SIGUSR1 run exited non-zero;"; }
    grep -q '^vyto objects (SIGUSR1):$' "$os_dir/usr1.err" &&
        grep -Eq '^  Left +1 +1 +0$' "$os_dir/usr1.err" || { os_ok=0; os_why="$os_why SIGUSR1 table missing;"; }
fi
if [ $os_ok = 1 ]; then
    echo "PASS objstats"
else
    echo "FAIL objstats ($os_why)"
    fail=1
fi
rm -rf tests/fixtures/objstats/.vyto-cache/cycle

exit $fail
