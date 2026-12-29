#!/bin/sh
# vyto/net/websocket/server: a hub in vyto/net/server's own loop, checked from
# the outside by a raw-socket client written from RFC 6455 (no library), and by
# vyto's own blocking client. Every group ends by checking the hub's objects
# were all released (a strong cycle would keep them).
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/websocket.sh
. "$(dirname "$0")/_prelude.sh"

if [ "$(uname -s)" = MINGW64_NT ] || ! command -v python3 >/dev/null 2>&1 \
   || ! command -v curl >/dev/null 2>&1; then
    echo "SKIP websocket (needs POSIX signals, python3 and curl)"
    exit 0
fi
hub="$CASE_TMP/websocket_hub"
cli="$CASE_TMP/websocket_client"
for p in hub:websocket_hub cli:websocket_client; do
    out="$CASE_TMP/${p#*:}"
    if ! ./vytoc build "tests/fixtures/${p#*:}.vt" -o "$out" > "$CASE_TMP/build.log" 2>&1; then
        cat "$CASE_TMP/build.log"; echo "FAIL websocket (build ${p#*:})"
        exit 1
    fi
done
check="python3 -I tests/fixtures/websocket_check.py"

# start MODE VAR=VALUE...: the hub, with sp its pid and port once it listens.
start() {
    _mode=$1; shift
    rm -f "$CASE_TMP/port"
    env "$@" "$hub" "$_mode" "$CASE_TMP/port" > "$CASE_TMP/log" 2>&1 &
    sp=$!
    _i=0
    while [ ! -s "$CASE_TMP/port" ] && [ $_i -lt 100 ]; do sleep 0.05; _i=$((_i + 1)); done
    port=$(cat "$CASE_TMP/port" 2>/dev/null)
    _i=0
    while ! $check "$port" up >/dev/null 2>&1 && [ $_i -lt 100 ]; do sleep 0.05; _i=$((_i + 1)); done
}
# ended NAME MS: the hub must exit 0 by itself within MS milliseconds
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
    echo "PASS $1"
}
# group NAME VAR=VALUE...: one group of websocket_check.py on a fresh hub,
# then its objects, then a SIGTERM with nothing open.
group() {
    _g=$1; shift
    start single "$@"
    $check "$port" "$_g" || fail=1
    $check "$port" objs || fail=1
    kill -TERM $sp
    ended "ws_${_g}_stopped" 3000
}

group protocol WS_MAX_MESSAGE=100000
group liveness WS_PING_MS=300 WS_IDLE_MS=1500 WS_CLOSE_MS=1000
group slow WS_MAX_QUEUED=65536 WS_CLOSE_MS=1000

# ---- vyto's own client
start single
"$cli" "$port" > "$CASE_TMP/client.out" 2>&1
cat > "$CASE_TMP/client.want" <<'EOF'
protocol chat.v2
text true echo:héllo
tag vyto
binary echo true
pong true
closed true 4000 [bye] open=false
no protocol []
client closed, open=false
refused 404 true
refused wss true
EOF
if cmp -s "$CASE_TMP/client.out" "$CASE_TMP/client.want"; then
    echo "PASS ws_vyto_client"
else
    echo "FAIL ws_vyto_client"; diff "$CASE_TMP/client.want" "$CASE_TMP/client.out"; fail=1
fi
$check "$port" objs || fail=1
kill -TERM $sp
ended ws_client_stopped 3000

# ---- wss://: vyto's client over TLS, through a Python terminator in front
#      of the hub, with a CA made here. The default context must refuse it
#      (not in the system store), a context trusting it must work, and the
#      certificate's name must be checked.
if ! command -v openssl >/dev/null 2>&1; then
    echo "SKIP ws_wss (no openssl command to make a test certificate)"
elif ! ./vytoc build tests/fixtures/websocket_wss.vt -o "$CASE_TMP/websocket_wss" \
        > "$CASE_TMP/build.log" 2>&1; then
    if grep -q 'openssl/ssl.h\|lssl' "$CASE_TMP/build.log"; then
        echo "SKIP ws_wss (OpenSSL development files are not installed)"
    else
        cat "$CASE_TMP/build.log"; echo "FAIL ws_wss (build)"; fail=1
    fi
else
    t="$CASE_TMP/tls"
    mkdir -p "$t"
    openssl req -x509 -newkey rsa:2048 -nodes -keyout "$t/ca.key" -out "$t/ca.pem" \
        -days 2 -subj /CN=vyto-test-ca > "$t/openssl.log" 2>&1
    openssl req -newkey rsa:2048 -nodes -keyout "$t/srv.key" -out "$t/srv.csr" \
        -subj /CN=localhost >> "$t/openssl.log" 2>&1
    printf 'subjectAltName=DNS:localhost\n' > "$t/ext.cnf"
    openssl x509 -req -in "$t/srv.csr" -CA "$t/ca.pem" -CAkey "$t/ca.key" -CAcreateserial \
        -out "$t/srv.pem" -days 2 -extfile "$t/ext.cnf" >> "$t/openssl.log" 2>&1
    start single
    rm -f "$t/port"
    python3 -I tests/fixtures/websocket_tls_proxy.py "$t/port" "$t/srv.pem" "$t/srv.key" "$port" &
    pp=$!
    _i=0
    while [ ! -s "$t/port" ] && [ $_i -lt 100 ]; do sleep 0.05; _i=$((_i + 1)); done
    "$CASE_TMP/websocket_wss" "$(cat "$t/port")" "$t/ca.pem" > "$CASE_TMP/wss.out" 2>&1
    kill $pp 2>/dev/null; wait $pp 2>/dev/null
    cat > "$CASE_TMP/wss.want" <<'EOF2'
untrusted refused true
wrong name refused true
protocol chat.v1
echo:over tls
binary 70000 9
closed true 4000 [bye]
EOF2
    if cmp -s "$CASE_TMP/wss.out" "$CASE_TMP/wss.want"; then
        echo "PASS ws_wss"
    else
        echo "FAIL ws_wss"; diff "$CASE_TMP/wss.want" "$CASE_TMP/wss.out"; cat "$t/openssl.log"; fail=1
    fi
    $check "$port" objs || fail=1
    kill -TERM $sp
    ended ws_wss_stopped 3000
fi
# Only a program that imports vyto/net/websocket/wss links libssl.
if command -v ldd >/dev/null 2>&1; then
    if ldd "$cli" 2>/dev/null | grep -q libssl || ldd "$hub" 2>/dev/null | grep -q libssl; then
        echo "FAIL ws_no_libssl (a ws:// program links libssl)"; fail=1
    else
        echo "PASS ws_no_libssl"
    fi
fi

# ---- a real browser accepts our frames: headless Chrome opens /ws from a
#      same-origin page, exchanges text and binary, reads the subprotocol and
#      sees a clean close. The page reports back over HTTP.
chrome=""
for c in google-chrome chromium chromium-browser; do
    if command -v $c >/dev/null 2>&1; then chrome=$(command -v $c); break; fi
done
if [ -z "$chrome" ]; then
    echo "SKIP ws_browser (no google-chrome or chromium on PATH)"
else
    start single
    "$chrome" --headless=new --disable-gpu --no-sandbox --no-first-run \
        --user-data-dir="$CASE_TMP/chrome" "http://127.0.0.1:$port/page" > "$CASE_TMP/chrome.log" 2>&1 &
    cp=$!
    _i=0
    got=""
    while [ -z "$got" ] && [ $_i -lt 300 ]; do
        sleep 0.1; _i=$((_i + 1))
        got=$(curl -s -m 2 "http://127.0.0.1:$port/reported" 2>/dev/null)
    done
    kill $cp 2>/dev/null; wait $cp 2>/dev/null
    want="open chat.v2|text echo:héllo|binary 70000 7|tag browser|close 4000 bye clean=true"
    if [ "$got" = "$want" ]; then echo "PASS ws_browser"
    else echo "FAIL ws_browser (got '$got')"; fail=1; fi
    $check "$port" objs || fail=1
    kill -TERM $sp
    ended ws_browser_stopped 3000
fi

# ---- SIGTERM with connections open, one reactor and pre-fork
for mode in single prefork; do
    start $mode WS_CLOSE_MS=1000
    $check "$port" shutdown $sp || fail=1
    # The close timeout is 1 s; the drain budget 5 s would mean it was ignored.
    ended "ws_shutdown_exits_${mode}" 3000
done

exit $fail
