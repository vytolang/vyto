#!/bin/sh
# vyto/anim, vyto/os/reactor, Window.add_poll_fd
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/reactor.sh
. "$(dirname "$0")/_prelude.sh"

# --- a streamed response body, under the REACTOR ---
#
# 91_server covers the framing on the BLOCKING path. The two paths write a
# stream through entirely different code, and a fault injected into the
# reactor's terminator left all of 91_server green -- which is what this exists
# to catch.
#
# WRAPPED IN timeout, deliberately. Removing the rule that judges a streaming
# connection on its own deadline gets it swept mid-body, and the client then
# waits forever for bytes that stop arriving: the failure is a HANG, not a red
# assertion. A CI job without the wrapper would stall instead of reporting.
got=$(timeout 60 ./vytoc run tests/fixtures/server_stream_reactor.vt 2>&1)
rc=$?
if [ "$rc" -eq 124 ]; then
    echo "FAIL server_stream_reactor (TIMED OUT -- a stream was swept mid-body?)"
    fail=1
elif [ "$got" = "$(cat tests/fixtures/server_stream_reactor.expected)" ]; then
    echo "PASS server_stream_reactor"
else
    echo "FAIL server_stream_reactor"
    echo "--- expected ---"; cat tests/fixtures/server_stream_reactor.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- a streamed body whose source fails halfway (SRC_FAIL), both paths ---
#
# The connection must close without the chunked terminator, so a cut body is
# not mistaken for a whole one. Timeout-wrapped: with the reactor's arm
# removed, the failing source is asked again forever.
got=$(timeout 60 ./vytoc run tests/fixtures/server_stream_fail.vt 2>&1)
rc=$?
if [ "$rc" -eq 124 ]; then
    echo "FAIL server_stream_fail (TIMED OUT -- SRC_FAIL treated as more?)"
    fail=1
elif [ "$got" = "$(cat tests/fixtures/server_stream_fail.expected)" ]; then
    echo "PASS server_stream_fail"
else
    echo "FAIL server_stream_fail"
    echo "--- expected ---"; cat tests/fixtures/server_stream_fail.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- a source that hands over more than SRC_MAX_CHUNK in one pull, both paths ---
#
# The stream must FAIL (no terminator, ABORT_TOO_LARGE, not asked again), not
# lose the excess and carry on looking complete, as it did until 2026-12-29.
# Timeout-wrapped: under the old truncation nothing aborts, so the reactor half
# never stops.
got=$(timeout 60 ./vytoc run tests/fixtures/server_stream_too_large.vt 2>&1)
rc=$?
if [ "$rc" -eq 124 ]; then
    echo "FAIL server_stream_too_large (TIMED OUT -- an oversized pull truncated instead of failing?)"
    fail=1
elif [ "$got" = "$(cat tests/fixtures/server_stream_too_large.expected)" ]; then
    echo "PASS server_stream_too_large"
else
    echo "FAIL server_stream_too_large"
    echo "--- expected ---"; cat tests/fixtures/server_stream_too_large.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/os/reactor: EINTR — a signal while blocked in epoll_wait ---
#
# Needs a REAL external signal: raise(3) from a timer runs after wait() has
# already returned and never produces the EINTR this covers. So the binary is
# built, backgrounded, and signalled from here.
#
# Before the fix in socket_shim.c, the first signal a process received killed
# its event loop silently (exit 0). Reverting that arm makes this print
# got=0 / survived_eintr=false.
if ./vytoc build tests/fixtures/reactor_eintr.vt \
        -o tests/tmp/reactor_eintr >/dev/null 2>&1; then
    tests/tmp/reactor_eintr > tests/tmp/reactor_eintr.out 2>&1 &
    eintr_pid=$!
    # Each signal must land while the loop is asleep in epoll_wait, and early
    # enough that the handler exists (a SIGUSR1 before it kills the process).
    # /proc/PID/wchan names the kernel function the process sleeps in, so wait
    # for ep_poll rather than guessing with a sleep. A kernel that hides wchan
    # reads "0": then fall back to the guess (the guard timer is 10 s).
    asleep_in_epoll() {
        _i=0
        while [ $_i -lt 200 ]; do
            _w=$(cat "/proc/$1/wchan" 2>/dev/null)
            case "$_w" in *ep_poll*) return 0 ;; ""|0) sleep "$2"; return 0 ;; esac
            sleep 0.05; _i=$((_i + 1))
        done
    }
    asleep_in_epoll "$eintr_pid" 2
    kill -USR1 "$eintr_pid" 2>/dev/null
    sleep 0.1   # the first wakeup and back to sleep, before wchan is asked again
    asleep_in_epoll "$eintr_pid" 1
    kill -USR1 "$eintr_pid" 2>/dev/null
    wait "$eintr_pid" 2>/dev/null
    got=$(cat tests/tmp/reactor_eintr.out 2>/dev/null)
    if [ "$got" = "$(cat tests/fixtures/reactor_eintr.expected)" ]; then
        echo "PASS reactor_eintr"
    else
        echo "FAIL reactor_eintr"
        echo "--- expected ---"; cat tests/fixtures/reactor_eintr.expected
        echo "--- got ---"; printf '%s\n' "$got"
        fail=1
    fi
else
    echo "FAIL reactor_eintr (build)"
    fail=1
fi

exit $fail
