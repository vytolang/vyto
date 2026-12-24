#!/bin/sh
# vyto/desktop/channel: GUI <-> services over loopback
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/channel.sh
. "$(dirname "$0")/_prelude.sh"

# --- vyto/desktop/channel: GUI <-> services over loopback ---
# Server and clients are separate processes under a private VYTO_CHANNEL_DIR.
# basic/push/abuse/watch compare against goldens in tests/fixtures/channel;
# the rest check the transport promises: loopback only, an OS-chosen port held
# exclusively (two servers never share one, a restart gets a new one and the
# client follows), a stale discovery file is not trusted, and the token file
# is world-readable JSON (GUI users read it) written whole.
cd_=tests/tmp/channel; rm -rf "$cd_"; mkdir -p "$cd_"
VYTO_CHANNEL_DIR="$(pwd)/$cd_/dir"; export VYTO_CHANNEL_DIR
chf=tests/fixtures/channel
if ./vytoc build $chf/srv.vt -o "$cd_/srv" >/dev/null 2>&1 &&
   ./vytoc build $chf/cli.vt -o "$cd_/cli" >/dev/null 2>&1; then
    chan_port() { tr -d '\n' < "$VYTO_CHANNEL_DIR/vyto-test/$1.chan" | sed 's/.*"port":\([0-9]*\).*/\1/'; }
    chan_pid() { tr -d '\n' < "$VYTO_CHANNEL_DIR/vyto-test/$1.chan" 2>/dev/null | sed 's/.*"pid":\([0-9]*\).*/\1/'; }
    # Poll for a condition instead of sleeping a guess: a sleep is slower when
    # the machine is idle and wrong when it is loaded. 10 s cap.
    until_true() { _i=0; until eval "$1"; do [ $_i -ge 200 ] && return 1; sleep 0.05; _i=$((_i + 1)); done; }
    "$cd_/srv" > "$cd_/srv.log" 2>&1 & sp=$!
    i=0; while [ ! -f "$VYTO_CHANNEL_DIR/vyto-test/test.chan" ] && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
    for m in basic push abuse; do
        got=$("$cd_/cli" $m 2>&1)
        if [ "$got" = "$(cat $chf/$m.expected)" ]; then echo "PASS channel_$m"; else
            echo "FAIL channel_$m"; echo "$got" | diff $chf/$m.expected - | head; fail=1; fi
    done
    port=$(chan_port test)
    r="ok"
    ss -ltn 2>/dev/null | grep -q "127.0.0.1:$port " || r="no 127.0.0.1:$port listener"
    ss -ltn 2>/dev/null | grep ":$port " | grep -vq "127.0.0.1:$port " && r="also listening beyond loopback"
    [ "$r" = ok ] && echo "PASS channel_loopback_only" || { echo "FAIL channel_loopback_only ($r)"; fail=1; }
    f="$VYTO_CHANNEL_DIR/vyto-test/test.chan"
    mode=$(stat -c %a "$f")
    if [ "$mode" = 644 ] && python3 -c "import json,sys; d=json.load(open(sys.argv[1])); assert len(d['token'])==32 and d['pid']>0 and d['port']>0" "$f" 2>/dev/null &&
       ! ls "$VYTO_CHANNEL_DIR"/vyto-test/*.tmp* >/dev/null 2>&1; then
        echo "PASS channel_token_file"
    else
        echo "FAIL channel_token_file (mode $mode)"; fail=1
    fi
    # ports: a second server gets another port, both ephemeral; nothing else
    # can bind the first one while it is held. On Linux a LISTEN port cannot be
    # taken even with SO_REUSEADDR, so this guards Linux behaviour only (it
    # stayed green with the exclusive bind removed): the Windows hijack that
    # SO_EXCLUSIVEADDRUSE closes is checked on Windows by channel_probe.exe
    # steal (run.ps1), since Wine follows Linux socket rules.
    "$cd_/srv" other > /dev/null 2>&1 & sp2=$!
    i=0; while [ ! -f "$VYTO_CHANNEL_DIR/vyto-test/other.chan" ] && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
    p2=$(chan_port other)
    # awk, not `read`: this script changes IFS elsewhere
    lo=$(awk '{print $1}' /proc/sys/net/ipv4/ip_local_port_range)
    hi=$(awk '{print $2}' /proc/sys/net/ipv4/ip_local_port_range)
    steal=$(python3 -c "
import socket,sys
s=socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
try:
    s.bind(('127.0.0.1', int(sys.argv[1]))); s.listen(1); print('stolen')
except OSError: print('refused')" "$port")
    kill $sp2 2>/dev/null; wait $sp2 2>/dev/null
    r=ok
    [ "$p2" != "$port" ] || r="same port twice"
    [ "$port" -ge "$lo" ] && [ "$port" -le "$hi" ] && [ "$p2" -ge "$lo" ] && [ "$p2" -le "$hi" ] || r="outside $lo-$hi"
    [ "$steal" = refused ] || r="port could be taken by another socket"
    # restart: the client sees offline, a request in flight fails, the stale
    # file is not trusted, and the new port is followed
    "$cd_/cli" watch 7 > "$cd_/watch.txt" 2>&1 & wp=$!
    # kill the server once the watcher's slow request has reached it, so the
    # request is in flight when the server goes
    until_true '[ -e "$VYTO_CHANNEL_DIR/slow.started" ]' || r="the watcher's request never arrived"
    kill $sp; wait $sp 2>/dev/null
    stale=$("$cd_/cli" probe 2>&1)
    "$cd_/srv" > /dev/null 2>&1 & sp=$!
    # the killed server's file stays (that is the stale-file check above), so
    # wait for the new server to replace it
    until_true '[ "$(chan_pid test)" = "$sp" ]' || r="the restarted server wrote no discovery file"
    [ "$(chan_port test)" != "$port" ] || r="restart reused the port"
    wait $wp
    if [ "$(cat "$cd_/watch.txt")" = "$(cat $chf/watch.expected)" ]; then echo "PASS channel_restart"; else
        echo "FAIL channel_restart"; diff $chf/watch.expected "$cd_/watch.txt" | head; fail=1; fi
    [ "$stale" = "probe: false offline (not running)" ] || r="stale file: $stale"
    [ "$r" = ok ] && echo "PASS channel_ports" || { echo "FAIL channel_ports ($r)"; fail=1; }
    kill $sp 2>/dev/null; wait $sp 2>/dev/null
else
    echo "FAIL channel (build)"; fail=1
fi
# The GUI hookup (vyto/desktop/channel/gui): a real X11 window loop, idle,
# receives a push and closes. Needs Xvfb; headless windows end their loop
# when the event script runs out, so they cannot show an idle wait.
if command -v Xvfb >/dev/null 2>&1 && ./vytoc build $chf/gui_probe.vt -o "$cd_/gui_probe" >/dev/null 2>&1; then
    "$cd_/srv" > /dev/null 2>&1 & sp=$!
    i=0; until [ "$(tr -d '\n' < "$VYTO_CHANNEL_DIR/vyto-test/test.chan" 2>/dev/null | sed 's/.*"pid":\([0-9]*\).*/\1/')" = "$sp" ] ||
        [ $i -ge 200 ]; do sleep 0.05; i=$((i + 1)); done
    Xvfb -displayfd 3 -screen 0 800x600x24 -nolisten tcp 3>"$cd_/dpy" >"$cd_/xvfb.log" 2>&1 & xp=$!
    i=0; while [ ! -s "$cd_/dpy" ] && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
    got=$(DISPLAY=":$(cat "$cd_/dpy")" timeout 15 "$cd_/gui_probe" 2>&1)
    kill $sp $xp 2>/dev/null; wait $sp $xp 2>/dev/null
    if [ "$got" = "state: true
push: hello gui
window closed" ]; then echo "PASS channel_gui"; else
        echo "FAIL channel_gui (got: $got; display :$(cat "$cd_/dpy"))"; fail=1
        sed 's/^/  xvfb: /' "$cd_/xvfb.log" | tail -20
    fi
else
    echo "SKIP channel_gui (no Xvfb)"
fi
unset VYTO_CHANNEL_DIR
# Surface.waitTimeoutFds with two fds: C read the Vyto int[] as int*, so the
# second fd went unwatched and fd 0 was selected in its place (a window with
# two extra connections spun at 100% CPU on a stdin of /dev/null). Needs a
# real X display; each mode sets up the stdin that shows the bug.
wf_=tests/tmp/wait_fds; rm -rf "$wf_"; mkdir -p "$wf_"
if command -v Xvfb >/dev/null 2>&1 && ./vytoc build tests/fixtures/wait_fds.vt -o "$wf_/wait_fds" >/dev/null 2>&1; then
    Xvfb -displayfd 3 -screen 0 640x480x24 -nolisten tcp 3>"$wf_/dpy" >/dev/null 2>&1 & xp=$!
    i=0; while [ ! -s "$wf_/dpy" ] && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
    got=$(DISPLAY=":$(cat "$wf_/dpy")" MODE=idle timeout 15 "$wf_/wait_fds" </dev/null 2>&1)
    # stdin must be a pipe that stays open with nothing in it. The writer is
    # a background sleep, killed after: `sleep 5 | prog` made the shell wait
    # out all 5 s although prog is done at once.
    got2=$({ sleep 30 & echo $! > "$wf_/sleeper"; } | DISPLAY=":$(cat "$wf_/dpy")" MODE=second timeout 15 "$wf_/wait_fds" 2>&1)
    kill "$(cat "$wf_/sleeper")" 2>/dev/null
    kill $xp 2>/dev/null; wait $xp 2>/dev/null
    if [ "$got" = "idle wait lasts its timeout: true" ] && [ "$got2" = "second fd watched: true" ]; then
        echo "PASS wait_fds"
    else
        echo "FAIL wait_fds (got: $got / $got2)"; fail=1
    fi
else
    echo "SKIP wait_fds (no Xvfb)"
fi

exit $fail
