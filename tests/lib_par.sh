# ---- parallel section runner -----------------------------------------------
#
# Sourced by tests/run_tests.sh, run_tests_dev.sh, run_tests_charts.sh and
# run_tests_mobile.sh, and by the worker scripts par_run starts. Not executable on
# its own — it defines functions and expects the caller to have cd'd to the
# repo root and created tests/tmp.
#
# Every case in a parallel section compiles its own C, which is the expensive
# part and is CPU-bound. That is safe because .vyto-cache is keyed by ENTRY FILE
# (src/main.c), so two programs in one directory never write the same mod_*.c —
# before that, concurrent builds raced and failed intermittently with
# `undefined reference` to stdlib symbols.
#
# Cache safety is necessary but not sufficient: a section may only be run this
# way if its cases share no other mutable state. Sections that deliberately
# manipulate a shared cache (cross-compile, freestanding, the db driver
# contagion checks) or write to a fixed tests/tmp path stay sequential.
#
# Usage:  par_run <section-name> <worker-script-body-file> < list-of-args
# Each worker writes its whole verdict to tests/tmp/<section>/<key>, which is
# then replayed in sorted order — so a FAIL's expected/got block can never
# interleave with another worker's output, and the log reads identically run to
# run regardless of who finished first.
#
# par_finish sets `fail=1` in the CALLER's shell, so every sourcing script must
# have `fail` initialised before calling it.
TEST_JOBS=${VYTO_TEST_JOBS:-$(nproc 2>/dev/null || echo 4)}

par_dir() { echo "tests/tmp/par_$1"; }

# par_begin <section>: fresh results dir, emit its path
par_begin() {
    d=$(par_dir "$1"); rm -rf "$d"; mkdir -p "$d"; echo "$d"
}

# par_run <section> <worker>: run the worker over stdin, $1 = one input line.
# The worker is a standalone script, not a function: `xargs` starts a fresh
# shell that would not inherit one.
par_run() {
    _d=$(par_dir "$1"); _w="$_d/.worker"
    cat > "$_w"; chmod +x "$_w"
    if [ -s "$_d/.queue" ]; then
        # -d '\n': one QUEUE LINE is one argument. Without it xargs splits on
        # any whitespace, which silently shreds a line that carries fields or a
        # path containing a space.
        xargs -d '\n' -P "$TEST_JOBS" -n1 "$_w" < "$_d/.queue"
    fi
    rm -f "$_w" "$_d/.queue"
}

# par_finish <section>: replay verdicts sorted, then recover the failure flag
# (it cannot cross a pipe or subshell).
par_finish() {
    _d=$(par_dir "$1")
    for _f in $(ls "$_d" 2>/dev/null | sort); do cat "$_d/$_f"; done
    if grep -rq '^FAIL ' "$_d" 2>/dev/null; then fail=1; fi
    rm -rf "$_d"
}

# ---- golden check --------------------------------------------------------------
#
# golden_check <label> <expected-file> <section> -- <command...>
#
# Runs the command, prints a PASS line or a FAIL block on stdout, and returns
# 0/1. The point of having one of these is what it refuses to score as a pass,
# each of which the old `got=$(cmd 2>&1); [ "$got" = "$(cat exp)" ]` idiom let
# through:
#
#   * a crash after correct output. `vytoc run` execs the program, so a segfault
#     after the last line is only visible in the exit status, which `$(...)`
#     discards. The shell's "Segmentation fault" goes to the runner's terminal,
#     not into the comparison.
#   * a trailing-newline difference. `$(...)` strips trailing newlines from both
#     sides, so a missing or extra final line break was invisible. Output is
#     compared byte for byte with cmp instead.
#   * a hang. Every case runs under timeout, so a stuck program becomes a FAIL
#     with a reason instead of a suite that never finishes. VYTO_TEST_TIMEOUT
#     overrides the limit; it covers the build too, and a cold UI build under a
#     loaded machine is the slowest legitimate case.
#
# stdout and stderr still go to the one capture, interleaved as before: the
# goldens record panics and diagnostics alongside normal output.
#
# On failure the captured output is kept at tests/tmp/got/<section>/<label> so
# it can be inspected or copied over the golden; on a pass it is removed. It
# lives outside the par_* results dir because par_finish prints every file in
# that dir: the log would carry the raw capture on top of the diff.
#
# Every timeout here is `timeout --foreground`. Without it GNU timeout moves
# itself into its own process group, so Ctrl-C on the suite kills xargs and the
# workers but not the cases, which run on in the background — and a stray build
# racing the next run is the failure mode that "never clear a cache during a
# suite run" warns about. Measured in a pty: 2 of 2 cases survived Ctrl-C by
# default, 0 of 2 with --foreground. The cost is that only the direct child is
# timed out; for `vytoc run` that is the program itself, since vytoc execs it,
# so only a C compiler hung mid-build would outlive its case.
GOLDEN_TIMEOUT=${VYTO_TEST_TIMEOUT:-300}

golden_check() {
    _gl=$1; _ge=$2; _gs=$3; shift 4
    _gd=tests/tmp/got/$_gs; mkdir -p "$_gd"; _gg="$_gd/$_gl"
    timeout --foreground -k 10 "$GOLDEN_TIMEOUT" "$@" > "$_gg" 2>&1
    _grc=$?
    if [ "$_grc" -eq 0 ] && cmp -s "$_gg" "$_ge"; then
        rm -f "$_gg"; echo "PASS $_gl"; return 0
    fi
    if [ "$_grc" -eq 124 ]; then _gw="timed out after ${GOLDEN_TIMEOUT}s"
    elif [ "$_grc" -eq 137 ]; then
        # 128+9: timeout's -k after SIGTERM was ignored, or a SIGKILL from
        # elsewhere (the OOM killer). The status cannot tell them apart.
        _gw="killed by signal 9 (timed out and ignored SIGTERM, or the OOM killer)"
    elif [ "$_grc" -gt 128 ]; then _gw="killed by signal $((_grc - 128))"
    elif [ "$_grc" -ne 0 ]; then _gw="exited with status $_grc"
    elif [ "$(cat "$_gg")" = "$(cat "$_ge")" ]; then _gw="output differs only in trailing newlines"
    else _gw="output differs from the golden"
    fi
    echo "FAIL $_gl ($_gw)"
    if [ ! -f "$_ge" ]; then
        echo "  no golden at $_ge"
    elif ! cmp -s "$_gg" "$_ge"; then
        diff -u --label "expected ($_ge)" --label got "$_ge" "$_gg" | head -80
    fi
    echo "  output kept at $_gg"
    return 1
}
