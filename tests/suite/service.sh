#!/bin/sh
# vyto/desktop/service and vytoc --installer
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/service.sh
. "$(dirname "$0")/_prelude.sh"

# --- vyto/desktop/service ---
# As an ordinary program: SIGTERM (what systemd sends) must reach stopping()
# and wake a 60 s wait() at once. Under a NOTIFY_SOCKET it must also report
# service mode and send READY=1 then STOPPING=1 — checked with a datagram
# listener standing in for systemd. INVOCATION_ID is stripped: it leaks into
# whole desktop sessions and must not count as "started by systemd".
sv=tests/tmp/service; rm -rf "$sv"; mkdir -p "$sv"
until_exists() {   # until_exists <path>: poll, 10 s cap
    _i=0; while [ ! -e "$1" ] && [ $_i -lt 200 ]; do sleep 0.05; _i=$((_i + 1)); done
}
if ./vytoc build tests/fixtures/service_console.vt -o "$sv/svc" >/dev/null 2>&1; then
    SVC_READY="$sv/plain.ready" env -u INVOCATION_ID -u NOTIFY_SOCKET "$sv/svc" > "$sv/plain.txt" 2>&1 &
    sp=$!; until_exists "$sv/plain.ready"; kill -TERM "$sp" 2>/dev/null; wait "$sp"
    if [ "$(cat "$sv/plain.txt")" = "service mode: false
running
stopped after 1 tick(s), early: true
exited cleanly" ]; then
        echo "PASS service_sigterm"
    else
        echo "FAIL service_sigterm (got: $(cat "$sv/plain.txt"))"; fail=1
    fi
    python3 - "$sv/notify.sock" > "$sv/notify.txt" 2>&1 <<'PY' &
import socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
s.bind(sys.argv[1]); s.settimeout(10)
try:
    for _ in range(2): print(s.recv(256).decode(), flush=True)
except Exception as e:
    print("ERR", e)
PY
    lp=$!; until_exists "$sv/notify.sock"
    SVC_READY="$sv/notified.ready" env -u INVOCATION_ID NOTIFY_SOCKET="$(pwd)/$sv/notify.sock" \
        "$sv/svc" > "$sv/notified.txt" 2>&1 &
    sp=$!; until_exists "$sv/notified.ready"; kill -TERM "$sp" 2>/dev/null; wait "$sp"; wait "$lp"
    if head -1 "$sv/notified.txt" | grep -qx "service mode: true" &&
       [ "$(cat "$sv/notify.txt")" = "READY=1
STOPPING=1" ]; then
        echo "PASS service_sd_notify"
    else
        echo "FAIL service_sd_notify (notify: $(cat "$sv/notify.txt"))"; fail=1
    fi
else
    echo "FAIL service_sigterm (build)"; fail=1
fi
# The systemd unit, and install/state/uninstall into a temp unit dir.
rm -rf "$sv/units"; mkdir -p "$sv/units"
got=$(VYTO_SYSTEMD_DIR="$(pwd)/$sv/units" ./vytoc run tests/fixtures/service_unit.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/service_unit.expected)" ]; then
    echo "PASS service_unit"
else
    echo "FAIL service_unit"; echo "$got" | diff tests/fixtures/service_unit.expected - | head; fail=1
fi
if ./vytoc build tests/fixtures/service_freestanding.vt --freestanding --cc gcc \
        -o examples/.vyto-cache/libsvc_fs.a >/dev/null 2>&1; then
    sobj=$(nm -A examples/.vyto-cache/libsvc_fs.a 2>/dev/null \
        | awk '/ T vsvc_state$/ { split($1, a, ":"); print a[2]; exit }')
    sund=$(nm -A examples/.vyto-cache/libsvc_fs.a 2>/dev/null | grep -c ":$sobj: *U ")
    if [ -n "$sobj" ] && [ "$sund" -eq 0 ]; then
        echo "PASS freestanding_service_stub"
    else
        echo "FAIL freestanding_service_stub ('$sobj' has $sund undefined symbols)"; fail=1
    fi
else
    echo "FAIL freestanding_service_stub (does not build freestanding)"; fail=1
fi
# --- vytoc --installer: the payload format, the manifest's service, flags ---
rm -rf tests/tmp/setup_pack; mkdir -p tests/tmp/setup_pack
got=$(./vytoc run tests/fixtures/setup_pack.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/setup_pack.expected)" ]; then
    echo "PASS setup_pack_roundtrip"
else
    echo "FAIL setup_pack_roundtrip"; echo "$got" | diff tests/fixtures/setup_pack.expected - | head; fail=1
fi
out=$(./vytoc run tests/fixtures/win_bad_service_manifest.vt 2>&1)
if [ $? -ne 0 ] && echo "$out" | grep -q 'service name "bad name!"' &&
   echo "$out" | grep -q 'service start "sometimes"'; then
    echo "PASS win_manifest_service_refused"
else
    echo "FAIL win_manifest_service_refused (got: $out)"; fail=1
fi
out=$(./vytoc build tests/fixtures/win_console_app.vt --installer 2>&1)
out2=$(./vytoc build tests/fixtures/win_console_app.vt --target windows-x64 --per-user 2>&1)
if echo "$out" | grep -q "makes a Windows setup.exe" && echo "$out2" | grep -q "pass --installer too"; then
    echo "PASS installer_flags_refused"
else
    echo "FAIL installer_flags_refused (got: $out | $out2)"; fail=1
fi
# Suite manifests: every wrong .program/.serviceFor/.dependsOn is named.
out=$(./vytoc run tests/fixtures/win_bad_suite_manifest.vt 2>&1)
r=ok
for want in 'program id "Bad Id"' 'program "dup" is declared twice' '"readme.txt" is not a .vt file' \
            'program "ghost", which no .program() declares' 'no service "Nowhere"' 'form a cycle'; do
    echo "$out" | grep -qF "$want" || r="missing: $want"
done
[ "$r" = ok ] && echo "PASS win_manifest_programs_refused" || { echo "FAIL win_manifest_programs_refused ($r)"; fail=1; }

exit $fail
