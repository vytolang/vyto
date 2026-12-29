#!/bin/sh
# vyto/net/http Request.publicOnly and host_is_public: a request for a URL
# someone outside chose connects to public addresses only, checked on the
# address curl connects to; host_is_public judges a host by the same rules
# (loopback, private, CGNAT, link-local, multicast, documentation, IPv4 in
# IPv6). No network: every host below is a literal or resolves locally.
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/http_public.sh
. "$(dirname "$0")/_prelude.sh"

if ! command -v python3 >/dev/null 2>&1; then
    echo "SKIP http_public (needs python3)"
    exit 0
fi
bin="$CASE_TMP/http_public"
if ! ./vytoc build tests/fixtures/http_public.vt -o "$bin" > "$CASE_TMP/build.log" 2>&1; then
    cat "$CASE_TMP/build.log"; echo "FAIL http_public (build)"
    exit 1
fi
ck() {   # NAME COND DETAIL
    if [ "$2" = 1 ]; then echo "PASS $1"; else echo "FAIL $1 ($3)"; fail=1; fi
}
yes() { if eval "$1"; then echo 1; else echo 0; fi; }

"$bin" hosts > "$CASE_TMP/hosts.out"
v() { sed -n "s/^$1=//p" "$CASE_TMP/hosts.out"; }
not_public=""
for h in 127.0.0.1 127.8.9.10 10.1.2.3 172.16.0.1 172.31.255.255 192.168.1.1 169.254.169.254 100.64.0.1 0.0.0.0 224.0.0.1 \
         255.255.255.255 192.0.2.10 198.18.0.1 203.0.113.5 ::1 '\[::1\]' :: ::ffff:127.0.0.1 fd00::1 fe80::1 ff02::1 2001:db8::1 \
         64:ff9b::a00:1 2002:a00:1:: localhost; do
    [ "$(v "$h")" = 0 ] || not_public="$not_public $h=$(v "$h")"
done
ck http_public_refuses_internal "$(yes '[ -z "$not_public" ]')" "judged public:$not_public"
public=""
for h in 172.32.0.1 100.128.0.1 8.8.8.8 41.90.64.1 ::ffff:8.8.8.8 64:ff9b::808:808 2001:4860:4860::8888; do
    [ "$(v "$h")" = 1 ] || public="$public $h=$(v "$h")"
done
ck http_public_allows_public "$(yes '[ -z "$public" ]')" "judged not public:$public"
ck http_public_unresolved "$(yes '[ "$(v no-such-host.invalid)" = -1 ]')" "$(v no-such-host.invalid)"

# a server on loopback that counts what reaches it
cat > "$CASE_TMP/server.py" <<'PY'
import http.server, sys, threading
hits = 0
class H(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        global hits
        if self.path == "/big":            # 10 MB, with a length
            body = b"x" * (10 * 1024 * 1024)
            self.send_response(201); self.send_header("Content-Length", str(len(body))); self.end_headers()
            self.wfile.write(body); return
        if self.path == "/endless":        # never ends: no length, closed only by the client
            self.send_response(200); self.end_headers()
            try:
                while True: self.wfile.write(b"y" * 65536)
            except Exception: return
        if self.path == "/hits":
            body = str(hits).encode()
        else:
            hits += 1
            body = b"hello"
        self.send_response(200); self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
    def log_message(self, *a): pass
s = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
open(sys.argv[1], "w").write(str(s.server_address[1]))
s.serve_forever()
PY
python3 -I "$CASE_TMP/server.py" "$CASE_TMP/port" 2> "$CASE_TMP/server.log" &
sp=$!
trap 'kill $sp 2>/dev/null' EXIT
i=0; while [ ! -s "$CASE_TMP/port" ] && [ $i -lt 100 ]; do sleep 0.05; i=$((i + 1)); done
U="http://127.0.0.1:$(cat "$CASE_TMP/port")"
hits() { curl -s "$U/hits" 2>/dev/null || python3 -I -c 'import sys,urllib.request; print(urllib.request.urlopen(sys.argv[1]).read().decode())' "$U/hits"; }

out=$("$bin" send "$U/x")
ck http_public_only_blocked "$(yes 'printf "%s" "$out" | grep -q "^public_only blocked=true error=7 sent=0 status=0$"')" "$out"
ck http_public_plain_reaches "$(yes 'printf "%s" "$out" | grep -q "^plain blocked=false error=0 status=200$"')" "$out"
ck http_public_blocked_never_arrived "$(yes '[ "$(hits)" = 1 ]')" "$(hits) requests arrived"
out=$("$bin" send "http://localhost:$(cat "$CASE_TMP/port")/x")
ck http_public_name_checked_after_lookup "$(yes 'printf "%s" "$out" | grep -q "^public_only blocked=true error=7"')" "$out"
out=$("$bin" pool "$U/x")
ck http_public_only_in_pool "$(yes '[ "$out" = "pool blocked=true error=7" ]')" "$out"
ck http_public_pool_never_arrived "$(yes '[ "$(hits)" = 2 ]')" "$(hits) requests arrived"

# Request.maxResponseBytes: the body is cut at the cap, the transfer stops
# there (an endless answer returns at once, not at the 10 s timeout), and the
# status is the server's.
out=$("$bin" cap "$U/big" 65536)
ck http_cap_big "$(yes 'printf "%s" "$out" | grep -q "^cap status=201 error=0 len=65536 truncated=true fast=true$"')" "$out"
ck http_cap_big_pool "$(yes 'printf "%s" "$out" | grep -q "^poolcap status=201 len=65536 truncated=true$"')" "$out"
out=$("$bin" cap "$U/endless" 100000)
ck http_cap_endless_stops "$(yes 'printf "%s" "$out" | grep -q "^cap status=200 error=0 len=100000 truncated=true fast=true$"')" "$out"
out=$("$bin" cap "$U/x" 5)
ck http_cap_exact_fit "$(yes 'printf "%s" "$out" | grep -q "^cap status=200 error=0 len=5 truncated=false"')" "$out"
out=$("$bin" cap "$U/x" 4)
ck http_cap_one_short "$(yes 'printf "%s" "$out" | grep -q "^cap status=200 error=0 len=4 truncated=true"')" "$out"
out=$("$bin" cap "$U/big" 0)
ck http_cap_zero_keeps_all "$(yes 'printf "%s" "$out" | grep -q "^cap status=201 error=0 len=10485760 truncated=false"')" "$out"

exit $fail
