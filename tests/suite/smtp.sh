#!/bin/sh
# vyto/net/smtp: a message reaches a tiny SMTP server whole (envelope, AUTH,
# dot-stuffing undone), a refused recipient fails the send, a required
# STARTTLS that is not offered sends nothing (no password, no message), and
# STARTTLS with a trusted certificate works.
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/smtp.sh
. "$(dirname "$0")/_prelude.sh"

if ! command -v python3 >/dev/null 2>&1; then
    echo "SKIP smtp (needs python3)"
    exit 0
fi
bin="$CASE_TMP/smtp_send"
if ! ./vytoc build tests/fixtures/smtp_send.vt -o "$bin" > "$CASE_TMP/build.log" 2>&1; then
    cat "$CASE_TMP/build.log"; echo "FAIL smtp (build)"
    exit 1
fi
pids=""
trap 'for p in $pids; do kill $p 2>/dev/null; done' EXIT
# start NAME [responder options]: a responder logging to $CASE_TMP/NAME/
start() {
    name=$1; shift
    mkdir -p "$CASE_TMP/$name"
    python3 -I tests/fixtures/smtp_responder.py "$CASE_TMP/$name.port" "$CASE_TMP/$name" "$@" 2> "$CASE_TMP/$name.err" &
    pids="$pids $!"
    i=0; while [ ! -s "$CASE_TMP/$name.port" ] && [ $i -lt 100 ]; do sleep 0.05; i=$((i + 1)); done
    eval "port_$name=$(cat "$CASE_TMP/$name.port")"
}
ck() {   # NAME COND DETAIL
    if [ "$2" = 1 ]; then echo "PASS $1"; else echo "FAIL $1 ($3)"; fail=1; fi
}
yes() { if eval "$1"; then echo 1; else echo 0; fi; }
# rec NAME N EXPR: a field of conversation N, through python's json
rec() { python3 -I -c 'import json,sys; r=json.load(open(sys.argv[1])); print(eval(sys.argv[2]))' "$CASE_TMP/$1/$2.json" "$3" 2>/dev/null; }
waitrec() { i=0; while [ ! -s "$CASE_TMP/$1/$2.json" ] && [ $i -lt 100 ]; do sleep 0.05; i=$((i + 1)); done; }

start plain
U="smtp://127.0.0.1:$port_plain"

# 1. a plain send with AUTH: the envelope, the credentials and the message arrive as sent
out=$("$bin" "$U" offered user@example.com 's3cret pass' -)
waitrec plain 1
ck smtp_sent "$(yes 'printf "%s" "$out" | grep -qx "ok=true" && printf "%s" "$out" | grep -qx "reply=250"')" "$out"
ck smtp_envelope "$(yes '[ "$(rec plain 1 "r[\"from\"] + \" \" + \" \".join(r[\"rcpt\"])")" = "<app@example.com> <ann@example.com> <bob@example.org>" ]')" "$(rec plain 1 'r')"
ck smtp_auth "$(yes '[ "$(rec plain 1 "\"|\".join(r[\"auth\"])")" = "user@example.com|s3cret pass" ]')" "$(rec plain 1 'r["auth"]')"
want='From: App <app@example.com>|To: ann@example.com|Subject: Hello||First line|.a line that starts with a dot|.|last line|'
ck smtp_data_whole "$(yes '[ "$(rec plain 1 "\"|\".join(r[\"data\"].split(\"\\r\\n\"))")" = "$want" ]')" "$(rec plain 1 'repr(r["data"])')"

# 2. no login: no AUTH command at all
"$bin" "$U" offered - - - > /dev/null
waitrec plain 2
ck smtp_no_auth_without_login "$(yes '[ "$(rec plain 2 "\"AUTH\" in r[\"commands\"]")" = "False" ] && [ "$(rec plain 2 "r[\"data\"] is not None")" = "True" ]')" "$(rec plain 2 'r["commands"]')"

# 3. TLS required, but the server offers no STARTTLS: nothing is sent, not even the password
out=$("$bin" "$U" required user@example.com 's3cret pass' -)
waitrec plain 3
ck smtp_tls_required_refused "$(yes 'printf "%s" "$out" | grep -qx "ok=false"')" "$out"
ck smtp_tls_required_nothing_sent "$(yes '[ "$(rec plain 3 "r[\"auth\"] is None and r[\"from\"] is None and r[\"data\"] is None")" = "True" ]')" "$(rec plain 3 'r')"

# 4. a refused recipient fails the whole send, and says the server's code
start refusing --refuse-rcpt bob@
out=$("$bin" "smtp://127.0.0.1:$port_refusing" offered - - -)
waitrec refusing 1
ck smtp_refused_rcpt_fails "$(yes 'printf "%s" "$out" | grep -qx "ok=false" && printf "%s" "$out" | grep -qx "reply=550"')" "$out"
ck smtp_refused_rcpt_no_data "$(yes '[ "$(rec refusing 1 "r[\"data\"] is None")" = "True" ]')" "$(rec refusing 1 'r')"

# 5. addresses that would smuggle a command, or are not one address, never reach curl
cr=$(printf 'evil@example.com\r\nRCPT TO:<x@example.com>')
out=$("$bin" "$U" offered - - - app@example.com "$cr")
ck smtp_crlf_rcpt_refused "$(yes 'printf "%s" "$out" | grep -qx "ok=false" && printf "%s" "$out" | grep -q "^error=recipient has a space"')" "$out"
out=$("$bin" "$U" offered - - - "<app@example.com>")
ck smtp_bracket_sender_refused "$(yes 'printf "%s" "$out" | grep -q "^error=sender has"')" "$out"
out=$("$bin" "http://127.0.0.1:$port_plain" offered - - -)
ck smtp_url_scheme_checked "$(yes 'printf "%s" "$out" | grep -q "^error=the URL must start with smtp"')" "$out"
[ -s "$CASE_TMP/plain/4.json" ] && r=0 || r=1
ck smtp_refusals_never_connected "$r" "a conversation 4 was logged"

# 6. nobody listening: fails, with no reply code
out=$("$bin" "smtp://127.0.0.1:1" offered - - -)
ck smtp_no_server "$(yes 'printf "%s" "$out" | grep -qx "ok=false" && printf "%s" "$out" | grep -qx "reply=0"')" "$out"

# 7. STARTTLS with a certificate the client trusts
if command -v openssl >/dev/null 2>&1; then
    openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj "/CN=127.0.0.1" \
        -addext "subjectAltName=IP:127.0.0.1" \
        -keyout "$CASE_TMP/key.pem" -out "$CASE_TMP/cert.pem" > "$CASE_TMP/openssl.log" 2>&1
    start tls --starttls "$CASE_TMP/cert.pem" "$CASE_TMP/key.pem"
    out=$("$bin" "smtp://127.0.0.1:$port_tls" required user@example.com 'pw' "$CASE_TMP/cert.pem")
    waitrec tls 1
    ck smtp_starttls_sent "$(yes 'printf "%s" "$out" | grep -qx "ok=true"')" "$out"
    ck smtp_starttls_before_auth "$(yes '[ "$(rec tls 1 "r[\"tls\"] and r[\"commands\"].index(\"STARTTLS\") < r[\"commands\"].index(\"AUTH\")")" = "True" ]')" "$(rec tls 1 'r["commands"]')"
    # an untrusted certificate: refused, nothing sent
    out=$("$bin" "smtp://127.0.0.1:$port_tls" required user@example.com 'pw' -)
    waitrec tls 2
    ck smtp_untrusted_cert_refused "$(yes 'printf "%s" "$out" | grep -qx "ok=false"')" "$out"
    ck smtp_untrusted_nothing_sent "$(yes '[ "$(rec tls 2 "r.get(\"auth\") is None and r.get(\"data\") is None")" = "True" ]')" "$(rec tls 2 'r')"
else
    echo "SKIP smtp_starttls (needs openssl): STARTTLS and certificate checks not tested"
fi

exit $fail
