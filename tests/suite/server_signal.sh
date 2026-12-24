#!/bin/sh
# vyto/net/server drains on SIGTERM and SIGINT: a request in progress when the
# signal arrives is still answered, then the process exits 0 by itself. A
# second SIGINT (Ctrl+C twice) closes what is left at once.
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/server_signal.sh
. "$(dirname "$0")/_prelude.sh"

if [ "$(uname -s)" = MINGW64_NT ] || ! command -v curl >/dev/null 2>&1; then
    echo "SKIP server_signal (needs POSIX signals and curl)"
    exit 0
fi
bin="$CASE_TMP/server_signal_drain"
if ! ./vytoc build tests/fixtures/server_signal_drain.vt -o "$bin" > "$CASE_TMP/build.log" 2>&1; then
    cat "$CASE_TMP/build.log"; echo "FAIL server_signal (build)"
    exit 1
fi

# start MODE: runs the fixture, sets sp (its pid) and port once it listens.
start() {
    rm -f "$CASE_TMP/port"
    "$bin" "$1" "$CASE_TMP/port" > "$CASE_TMP/log" 2>&1 &
    sp=$!
    _i=0
    while [ ! -s "$CASE_TMP/port" ] && [ $_i -lt 100 ]; do sleep 0.05; _i=$((_i + 1)); done
    port=$(cat "$CASE_TMP/port" 2>/dev/null)
    # up once / answers
    _i=0
    while ! curl -s -m 1 "http://127.0.0.1:$port/" >/dev/null 2>&1 && [ $_i -lt 100 ]; do sleep 0.05; _i=$((_i + 1)); done
}
# slow MS: a /slow request in the background, answered into $CASE_TMP/slow.out
slow() {
    rm -f "$CASE_TMP/slow.out" "$CASE_TMP/port.slow"
    curl -s -m 10 -w ' %{http_code}' "http://127.0.0.1:$port/slow?ms=$1" > "$CASE_TMP/slow.out" 2>&1 &
    cp=$!
    # the handler has started (it writes port.slow first)
    _i=0
    while [ ! -e "$CASE_TMP/port.slow" ] && [ $_i -lt 100 ]; do sleep 0.05; _i=$((_i + 1)); done
}
# ended NAME MS: the server must exit 0 within MS milliseconds
ended() {
    _i=0
    while kill -0 $sp 2>/dev/null && [ $_i -lt $(($2 / 50)) ]; do sleep 0.05; _i=$((_i + 1)); done
    if kill -0 $sp 2>/dev/null; then
        echo "FAIL $1 (still running after $2 ms)"; cat "$CASE_TMP/log"; fail=1
        kill -9 $sp $(pgrep -P $sp) 2>/dev/null
        return 1
    fi
    wait $sp; _rc=$?
    if [ $_rc -ne 0 ]; then echo "FAIL $1 (exit $_rc)"; cat "$CASE_TMP/log"; fail=1; return 1; fi
    return 0
}
answered() {   # NAME: the slow request got its whole answer
    wait $cp 2>/dev/null
    if [ "$(cat "$CASE_TMP/slow.out")" = "slow done 200" ]; then echo "PASS $1"
    else echo "FAIL $1 (got '$(cat "$CASE_TMP/slow.out")')"; cat "$CASE_TMP/log"; fail=1; fi
}

# ---- one reactor
start single
slow 1500
kill -TERM $sp
ended single_sigterm_exits 4000 && echo "PASS single_sigterm_exits"
answered single_sigterm_finishes_request
if curl -s -m 1 "http://127.0.0.1:$port/" >/dev/null 2>&1; then
    echo "FAIL single_stopped_refuses (something still answers on $port)"; fail=1
else
    echo "PASS single_stopped_refuses"
fi
grep -q "signal received: stopping" "$CASE_TMP/log" && grep -q "drain complete" "$CASE_TMP/log" \
    && echo "PASS single_drain_logged" || { echo "FAIL single_drain_logged"; cat "$CASE_TMP/log"; fail=1; }

# ---- pre-fork, the signal to the supervisor only: it stops its workers
start prefork
kids=$(pgrep -P $sp | tr '\n' ' ')
slow 1500
kill -TERM $sp
ended prefork_supervisor_sigterm_exits 6000 && echo "PASS prefork_supervisor_sigterm_exits"
answered prefork_supervisor_sigterm_finishes_request
left=""; for k in $kids; do kill -0 $k 2>/dev/null && left="$left $k"; done
[ -z "$left" ] && [ -n "$kids" ] && echo "PASS prefork_workers_gone" || { echo "FAIL prefork_workers_gone ($kids:$left)"; kill -9 $left 2>/dev/null; fail=1; }
# the workers' own lines reach the log (they end with _exit, which skips stdio)
grep -q "draining: 1 connections" "$CASE_TMP/log" \
    && echo "PASS prefork_worker_log_flushed" || { echo "FAIL prefork_worker_log_flushed"; cat "$CASE_TMP/log"; fail=1; }

# half SECONDS: a request whose headers never finish, held open, then closed.
# Returns once the server holds it: a connection still in the accept queue
# is dropped when the listener closes, and would make every check below
# about nothing. /live reports the answering worker's connections (itself
# included); under pre-fork, each try is a new connection, which the kernel
# may hand to the other worker, so it is asked until one says 2.
half() {
    rm -f "$CASE_TMP/half.ready"
    python3 -c "
import socket, time
s = socket.create_connection(('127.0.0.1', $port))
s.sendall(b'GET / HTTP/1.1\r\nHost: x\r\n')
open('$CASE_TMP/half.ready', 'w').close()
time.sleep($1)
" &
    pp=$!
    _i=0
    while [ ! -e "$CASE_TMP/half.ready" ] && [ $_i -lt 100 ]; do sleep 0.05; _i=$((_i + 1)); done
    _i=0
    while [ "$(curl -s -m 1 "http://127.0.0.1:$port/live")" != 2 ] && [ $_i -lt 100 ]; do sleep 0.05; _i=$((_i + 1)); done
    [ $_i -lt 100 ] || echo "  (the half-sent request was never seen held)"
}

# ---- pre-fork, SIGTERM to every process at once, as a service manager does:
# the second one a worker gets (forwarded by its supervisor) is the same
# stop, not a second interrupt: a half-sent request is still waited for
start prefork
kids=$(pgrep -P $sp | tr '\n' ' ')
slow 1500
kill -TERM $sp $kids
ended prefork_group_sigterm_exits 6000 && echo "PASS prefork_group_sigterm_exits"
answered prefork_group_sigterm_finishes_request
# and with only a half-sent request open (nothing else to keep it running)
start prefork
kids=$(pgrep -P $sp | tr '\n' ' ')
half 2
kill -TERM $sp $kids
sleep 1
if kill -0 $sp 2>/dev/null; then echo "PASS prefork_group_sigterm_still_drains"
else echo "FAIL prefork_group_sigterm_still_drains (it stopped without waiting)"; cat "$CASE_TMP/log"; fail=1; fi
ended prefork_group_sigterm_waited_exits 5000 && echo "PASS prefork_group_sigterm_waited_exits"
wait $pp 2>/dev/null

# ---- Ctrl+C twice: the first drains, waiting for a half-sent request; the
# second ends the wait at once instead of after the 5 s budget
start single
half 8
kill -INT $sp
sleep 0.5
if kill -0 $sp 2>/dev/null; then echo "PASS sigint_waits_for_half_request"
else echo "FAIL sigint_waits_for_half_request (it exited without waiting)"; fail=1; fi
kill -INT $sp
ended second_sigint_closes_now 1000 && echo "PASS second_sigint_closes_now"
grep -q "second interrupt" "$CASE_TMP/log" \
    && echo "PASS second_sigint_logged" || { echo "FAIL second_sigint_logged"; cat "$CASE_TMP/log"; fail=1; }
kill $pp 2>/dev/null; wait $pp 2>/dev/null

exit $fail
