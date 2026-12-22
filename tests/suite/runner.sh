#!/bin/sh
# tests/vytotest.c refuses what it exists to refuse
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/runner.sh
#
# Every verdict the rest of the suite gets comes from the runner, so a runner
# that passes too much passes everything. Each plan line below is built to be
# refused for one reason, and the check is on the REASON, not just on FAIL: a
# runner that failed a crash as "output differs" would still say FAIL here, and
# would no longer be checking the exit status at all.
. "$(dirname "$0")/_prelude.sh"

rt="$(pwd)/tests/tmp/vytotest"
if [ ! -x "$rt" ]; then
    cc -std=c99 -O2 -o "$rt" tests/vytotest.c || { echo "FAIL runner_selftest (cannot build it)"; exit 1; }
fi

# The nested runner works in its own directory, so its tests/tmp/case and
# tests/tmp/got are inside our scratch, not beside the real cases'.
w="$CASE_TMP/w"
mkdir -p "$w/tests/tmp"
printf 'hello\n' > "$w/g.txt"
printf 'hello' > "$w/g_nonl.txt"
cat > "$w/plan" <<'EOF'
case exact golden=g.txt -- printf 'hello\n'
case differs golden=g.txt -- printf 'world\n'
case no_nl golden=g_nonl.txt -- printf 'hello\n'
case extra_nl golden=g.txt -- printf 'hello\n\n'
case crash golden=g.txt -- printf 'hello\n'; kill -SEGV $$
case status golden=g.txt -- printf 'hello\n'; exit 3
case hang golden=g.txt timeout=1 -- printf 'hello\n'; exec sleep 30
case want1 golden=g.txt exit=1 -- printf 'hello\n'; exit 1
case want1_got0 golden=g.txt exit=1 -- printf 'hello\n'
case no_golden golden=missing.txt -- printf 'hello\n'
case s_ok -- echo "PASS s_ok"
case s_fail -- echo "PASS s_fail_a"; echo "FAIL s_fail_b"
case s_silent -- echo "compiled fine"
case s_status -- echo "PASS s_status"; exit 4
case s_killed -- echo "PASS s_killed"; kill -TERM $$
case base -- echo "FAIL base"
case dep needs=base -- echo "PASS dep"
case lock_a lock=L -- echo $(date +%s%N) > la; sleep 0.3; echo $(date +%s%N) >> la; echo "PASS lock_a"
case lock_b lock=L -- echo $(date +%s%N) > lb; sleep 0.3; echo $(date +%s%N) >> lb; echo "PASS lock_b"
case leftover -- (exec sleep 47) & echo $! > leftover.pid; echo "PASS leftover"
case env -- test -d "$CASE_TMP" && test "$CASE_NAME" = env && test ! -t 0 && echo "PASS env"
EOF
(cd "$w" && "$rt" -j 8 --times tests/tmp/times plan > out 2>&1)
rc=$?

expect() {   # expect <line that must appear in the nested run's output>
    if grep -qxF -- "$1" "$w/out"; then :; else
        echo "FAIL runner_selftest (no line: $1)"
        fail=1
    fi
}
expect "PASS exact"
expect "FAIL differs (output differs from the golden)"
expect "FAIL no_nl (output differs only in trailing newlines)"
expect "FAIL extra_nl (output differs only in trailing newlines)"
expect "FAIL crash (killed by signal 11)"
expect "FAIL status (exited with status 3)"
expect "FAIL hang (timed out after 1s)"
expect "PASS want1"
expect "FAIL want1_got0 (exited with status 0; want 1)"
expect "FAIL no_golden (no golden at missing.txt)"
expect "PASS s_ok"
expect "FAIL s_fail_b"
expect "FAIL s_silent (printed no PASS or SKIP line: it tested nothing)"
expect "FAIL s_status (exited with status 4)"
expect "FAIL s_killed (killed by signal 15)"
expect "SKIP dep (needs base, which did not pass)"
expect "PASS lock_a"
expect "PASS lock_b"
expect "PASS leftover"
expect "PASS env"
expect "vytotest: 7 passed, 13 failed, 1 skipped, in $(sed -n 's/^vytotest: 7 passed, 13 failed, 1 skipped, in \([0-9.]*s\) .*/\1/p' "$w/out") at -j 8"
[ "$rc" -eq 1 ] || { echo "FAIL runner_selftest (exited $rc with cases failing; want 1)"; fail=1; }

# A lock is exclusive: one case's interval ends before the other's begins.
if [ -s "$w/la" ] && [ -s "$w/lb" ]; then
    a0=$(sed -n 1p "$w/la"); a1=$(sed -n 2p "$w/la"); b0=$(sed -n 1p "$w/lb"); b1=$(sed -n 2p "$w/lb")
    if [ "$a1" -le "$b0" ] || [ "$b1" -le "$a0" ]; then :; else
        echo "FAIL runner_selftest (two cases holding lock L overlapped)"; fail=1
    fi
else
    echo "FAIL runner_selftest (the lock cases left no timestamps)"; fail=1
fi
# What a case leaves running is killed when it ends.
if kill -0 "$(cat "$w/leftover.pid" 2>/dev/null || echo 0)" 2>/dev/null; then
    echo "FAIL runner_selftest (a case's background process outlived it)"; fail=1
    kill "$(cat "$w/leftover.pid")" 2>/dev/null
fi
# A passing case's scratch goes; a failing one's stays, with its output.
[ -e "$w/tests/tmp/case/exact" ] && { echo "FAIL runner_selftest (a passing case kept its scratch)"; fail=1; }
[ -s "$w/tests/tmp/got/cases/differs" ] || { echo "FAIL runner_selftest (a failing case's output was not kept)"; fail=1; }

if [ "$fail" -eq 0 ]; then
    echo "PASS runner_selftest"
else
    echo "  the nested run's output:"; sed 's/^/    /' "$w/out"
fi
exit $fail
