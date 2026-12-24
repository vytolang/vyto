#!/bin/sh
# A signal the program watches does not cut a database socket wait short.
# PollSet.wait returns 0 ready on EINTR (socket_shim.c), which vyto/db/wire/io
# used to read as its deadline: every pgsql/mysql query in a program that
# watches a signal -- any vyto/net/server app, since run() drains on SIGTERM --
# failed with "timed out waiting for the server" when one arrived, and lost
# its connection. The wait now resumes for what is left of its deadline.
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/wire_signal.sh
. "$(dirname "$0")/_prelude.sh"

if [ "$(uname -s)" = MINGW64_NT ] || ! command -v python3 >/dev/null 2>&1; then
    echo "SKIP wire_signal (needs POSIX signals and python3)"
    exit 0
fi
bin="$CASE_TMP/wire_signal"
if ! ./vytoc build tests/fixtures/wire_signal.vt -o "$bin" > "$CASE_TMP/build.log" 2>&1; then
    cat "$CASE_TMP/build.log"; echo "FAIL wire_signal (build)"
    exit 1
fi

# serve MODE: a one-connection server. "late" answers hello 800 ms after the
# accept; "never" holds the connection. Writes $CASE_TMP/accepted on accept.
serve() {
    rm -f "$CASE_TMP/port" "$CASE_TMP/accepted"
    python3 -I -c '
import socket, sys, time
s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("127.0.0.1", 0)); s.listen(1)
open(sys.argv[1] + "/port", "w").write(str(s.getsockname()[1]))
c, _ = s.accept()
open(sys.argv[1] + "/accepted", "w").write("1")
if sys.argv[2] == "late":
    time.sleep(0.8); c.sendall(b"hello")
time.sleep(5)
' "$CASE_TMP" "$1" &
    pp=$!
    _i=0; while [ ! -s "$CASE_TMP/port" ] && [ $_i -lt 100 ]; do sleep 0.05; _i=$((_i + 1)); done
    port=$(cat "$CASE_TMP/port")
}

# run TIMEOUT_MS: the fixture, with five SIGHUPs 100 ms apart once the
# server has accepted it. Leaves its line in $out.
run() {
    "$bin" "$port" "$1" > "$CASE_TMP/out" 2>&1 &
    fp=$!
    _i=0; while [ ! -s "$CASE_TMP/accepted" ] && [ $_i -lt 100 ]; do sleep 0.05; _i=$((_i + 1)); done
    for _s in 1 2 3 4 5; do sleep 0.1; kill -HUP $fp 2>/dev/null; done
    wait $fp
    kill $pp 2>/dev/null; wait $pp 2>/dev/null
    out=$(cat "$CASE_TMP/out")
}
ms_of() { printf '%s\n' "$1" | sed -nE 's/.* after ([0-9]+) ms.*/\1/p'; }

serve late
run 3000
case "$out" in
    "got hello after "*) echo "PASS wire_read_survives_signals" ;;
    *) echo "FAIL wire_read_survives_signals: $out" ;;
esac
case "$out" in
    *"(0 signals)"*) echo "FAIL wire_signals_arrived (none counted, so nothing was tested): $out" ;;
    *) echo "PASS wire_signals_arrived" ;;
esac

serve never
run 1000
ms=$(ms_of "$out")
case "$out" in
    "failed: timed out waiting for the server after "*)
        if [ "${ms:-0}" -ge 900 ] && [ "$ms" -lt 2500 ]; then echo "PASS wire_deadline_still_kept ($ms ms)"
        else echo "FAIL wire_deadline_still_kept: $out"; fi ;;
    *) echo "FAIL wire_deadline_still_kept: $out" ;;
esac
