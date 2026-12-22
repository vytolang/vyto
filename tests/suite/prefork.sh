#!/bin/sh
# vyto/net/server pre-fork: a worker must not outlive its supervisor.
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/prefork.sh
. "$(dirname "$0")/_prelude.sh"

# Nothing used to end a worker whose supervisor was gone: it kept the port and
# served on, an orphan. A stop that SIGTERMs the workers and then the
# supervisor (a test harness's cleanup) left one behind every time, because the
# supervisor re-forked in between. Linux only: the fix is PR_SET_PDEATHSIG
# (server_shim.c vt_srv_fork), and other systems have no equivalent.
if [ "$(uname -s)" != Linux ]; then
    echo "SKIP prefork_orphan (Linux only)"
    exit 0
fi
bin="$CASE_TMP/prefork_orphan"
if ! ./vytoc build tests/fixtures/prefork_orphan.vt -o "$bin" >/dev/null 2>&1; then
    echo "FAIL prefork_orphan (build)"
    exit 1
fi

# workers SUP: the supervisor's children, one per line.
workers() { pgrep -P "$1"; }
# gone PIDS...: true once none of PIDS is running, within 3 s.
gone() {
    _i=0
    while [ $_i -lt 60 ]; do
        _left=0
        for _p in "$@"; do kill -0 "$_p" 2>/dev/null && _left=1; done
        [ $_left = 0 ] && return 0
        sleep 0.05; _i=$((_i + 1))
    done
    return 1
}
# start: runs the server, sets sup and kids once both workers are up.
start() {
    "$bin" > "$CASE_TMP/log" 2>&1 &
    sup=$!
    _i=0
    while [ "$(workers $sup | wc -l)" -lt 2 ] && [ $_i -lt 100 ]; do sleep 0.05; _i=$((_i + 1)); done
    kids=$(workers $sup | tr '\n' ' ')
}
check() {   # NAME: kills the supervisor; every worker must follow it
    kill -9 "$sup" 2>/dev/null; wait "$sup" 2>/dev/null
    if [ -z "$kids" ]; then
        echo "FAIL $1 (the workers never started)"; cat "$CASE_TMP/log"; fail=1
    elif gone $kids; then
        echo "PASS $1"
    else
        echo "FAIL $1 (workers $kids outlived the supervisor)"; fail=1
        kill $kids 2>/dev/null
    fi
}

start
check prefork_supervisor_killed

# The cleanup that found it: SIGTERM the workers, let the supervisor re-fork,
# then kill the supervisor. The re-forked workers are the ones that stayed.
start
old=$kids
kill $old 2>/dev/null
_i=0
while [ $_i -lt 100 ]; do
    kids=$(workers $sup | tr '\n' ' ')
    _new=0; for _p in $kids; do case " $old " in *" $_p "*) ;; *) _new=$((_new + 1)) ;; esac; done
    [ $_new -ge 2 ] && break
    sleep 0.05; _i=$((_i + 1))
done
check prefork_refork_then_supervisor_killed

exit $fail
