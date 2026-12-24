#!/bin/sh
# vyto/net/http HttpPool.maxHostConnections: a burst to one host opens at most
# the cap's connections, and a request still waiting for one when its timeout
# runs out is reported as never sent.
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/http_pool.sh
. "$(dirname "$0")/_prelude.sh"

if ! command -v python3 >/dev/null 2>&1 || ! command -v curl >/dev/null 2>&1; then
    echo "SKIP http_pool (needs python3 and curl)"
    exit 0
fi
bin="$CASE_TMP/http_pool_cap"
if ! ./vytoc build tests/fixtures/http_pool_cap.vt -o "$bin" > "$CASE_TMP/build.log" 2>&1; then
    cat "$CASE_TMP/build.log"; echo "FAIL http_pool (build)"
    exit 1
fi
python3 tests/fixtures/http_pool_cap.py "$CASE_TMP/port" 2> "$CASE_TMP/server.log" &
pp=$!
trap 'kill $pp 2>/dev/null' EXIT
i=0; while [ ! -s "$CASE_TMP/port" ] && [ $i -lt 100 ]; do sleep 0.05; i=$((i + 1)); done
U="http://127.0.0.1:$(cat "$CASE_TMP/port")"

# run N CAP MODE TIMEOUT MS: one burst; sets out (the fixture's line) and the
# server's counts conns, max_active
run() {
    curl -s "$U/reset" > /dev/null
    out=$("$bin" "$U/?ms=$5" "$1" "$2" "$3" "$4" | head -1)
    stats=$(curl -s "$U/stats")
    conns=$(printf '%s' "$stats" | sed -n 's/.*"conns": \([0-9]*\).*/\1/p')
    max_active=$(printf '%s' "$stats" | sed -n 's/.*"max_active": \([0-9]*\).*/\1/p')
}
ck() {   # NAME COND DETAIL
    if [ "$2" = 1 ]; then echo "PASS $1"; else echo "FAIL $1 ($3)"; fail=1; fi
}
yes() { if eval "$1"; then echo 1; else echo 0; fi; }

# 1,000 requests, cap 16, keep-alive: 16 connections, reused for all of them
run 1000 16 reuse 20000 3
ck pool_cap_all_answered "$(yes '[ "$out" = "ok=1000 failed=0 unsent=0" ]')" "$out"
ck pool_cap_connections "$(yes '[ "$conns" -le 16 ] && [ "$conns" -ge 2 ]')" "$conns connections"
ck pool_cap_concurrency "$(yes '[ "$max_active" -le 16 ] && [ "$max_active" -ge 8 ]')" "$max_active at once"

# the same burst with no cap: the server does see more than 16 at once, so
# the check above can fail
run 200 0 reuse 20000 100
ck pool_uncapped_exceeds "$(yes '[ "$max_active" -gt 16 ]')" "$max_active at once ($out)"

# a fresh connection per request (atMostOnce), cap 4
run 100 4 fresh 20000 3
ck pool_cap_fresh "$(yes '[ "$out" = "ok=100 failed=0 unsent=0" ] && [ "$conns" -eq 100 ] && [ "$max_active" -le 4 ]')" \
   "$out, $conns connections, $max_active at once"

# cap 1, four 400 ms requests, 1 s timeouts: the wait for the connection
# counts, so two are answered, the third times out mid-request (sent), and
# the fourth never leaves the pool (SENT_NONE: safe to send again)
run 4 1 fresh 1000 400
ck pool_wait_counts_in_timeout "$(yes '[ "$out" = "ok=2 failed=2 unsent=1" ]')" "$out"

exit $fail
