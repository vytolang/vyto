#!/bin/sh
# vyto/desktop: dialogs, open, per-user folders
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/desktop.sh
. "$(dirname "$0")/_prelude.sh"

# --- vyto/desktop: dialogs, open, per-user folders ---
# The dialog programs are fakes (tests/fixtures/desktop/fake_dialog.sh) that
# log every argv element and replay canned answers, so each backend's exact
# command line is checked against a golden: the same fixture once as zenity,
# once as kdialog, once with no program at all. The hostile-title call is the
# shell-injection check — the title must arrive as one argument, unchanged,
# and the file it tries to create must not exist afterwards.
dk=tests/tmp/desktop; rm -rf "$dk"
for b in zenity kdialog none; do
    bd=$dk/$b; mkdir -p "$bd/bin"
    if [ "$b" = none ]; then
        prog=/nonexistent/zenity; fdir=
    else
        cp tests/fixtures/desktop/fake_dialog.sh "$bd/bin/$b"
        cp tests/fixtures/desktop/replies.txt "$bd/replies"
        prog=$(pwd)/$bd/bin/$b; fdir=$(pwd)/$bd
    fi
    got=$(cd "$bd" && FAKE_DIR=$fdir VYTO_DESKTOP_DIALOG=$prog \
          ../../../../vytoc run ../../../../tests/fixtures/desktop_dialogs.vt 2>&1)
    if [ "$got" = "$(cat tests/fixtures/desktop_dialogs.$b.expected)" ] && [ ! -e "$bd/pwned" ]; then
        echo "PASS desktop_dialogs_$b"
    else
        echo "FAIL desktop_dialogs_$b"
        echo "$got" | diff tests/fixtures/desktop_dialogs.$b.expected - | head -20
        fail=1
    fi
done
# zenity 4 (GTK 4) refuses the options it dropped; they must not be passed.
bd=$dk/zenity4; mkdir -p "$bd/bin"
cp tests/fixtures/desktop/fake_dialog.sh "$bd/bin/zenity"
cp tests/fixtures/desktop/replies.txt "$bd/replies"
(cd "$bd" && FAKE_ZENITY_VERSION=4.0.1 FAKE_DIR=$(pwd) VYTO_DESKTOP_DIALOG=$(pwd)/bin/zenity \
    ../../../../vytoc run ../../../../tests/fixtures/desktop_dialogs.vt >/dev/null 2>&1)
if [ -s "$bd/log" ] && ! grep -q -- "--attach\|--confirm-overwrite" "$bd/log"; then
    echo "PASS desktop_zenity4_flags"
else
    echo "FAIL desktop_zenity4_flags (GTK 3-only options passed to zenity 4)"
    fail=1
fi
# openUrl: refused schemes never reach xdg-open; accepted ones arrive whole.
# xdg-open runs detached, so give its log a moment to appear.
bd=$dk/open; mkdir -p "$bd/bin"
cp tests/fixtures/desktop/fake_dialog.sh "$bd/bin/xdg-open"
got=$(cd "$bd" && FAKE_DIR=$(pwd) VYTO_DESKTOP_OPEN=$(pwd)/bin/xdg-open \
      ../../../../vytoc run ../../../../tests/fixtures/desktop_open.vt 2>&1)
for _ in $(seq 1 200); do   # 10 s cap
    [ "$(grep -c '^xdg-open:' "$bd/log" 2>/dev/null)" -ge 3 ] && break
    sleep 0.05
done
want="https: true
mailto: true
javascript: false
file: false
bare path: false
empty: false
scheme only: false
newline: false
dash path: true"
if [ "$got" = "$want" ] && [ "$(grep -c '^xdg-open:' "$bd/log")" -eq 3 ] &&
   grep -qxF "  [https://example.com/a b?q=1&x='y']" "$bd/log" &&
   grep -qxF "  [./-x]" "$bd/log" && ! grep -q "javascript\|passwd\|xterm" "$bd/log"; then
    echo "PASS desktop_open_url"
else
    echo "FAIL desktop_open_url (got: $got)"; cat "$bd/log" 2>/dev/null
    fail=1
fi
# Per-user folders: XDG values win when absolute, a relative one is ignored
# (the spec says so), and an app name that is not a plain name gives "".
got=$(env -u XDG_CONFIG_HOME -u XDG_CACHE_HOME HOME=/home/t XDG_DATA_HOME=relative/x \
      ./vytoc run tests/fixtures/desktop_dirs.vt 2>&1)
got2=$(XDG_CONFIG_HOME=/cfg XDG_DATA_HOME=/dat XDG_CACHE_HOME=/c HOME=/home/t \
       ./vytoc run tests/fixtures/desktop_dirs.vt 2>&1 | head -3 | tr '\n' ' ')
if [ "$got" = "config: /home/t/.config/myapp
data: /home/t/.local/share/myapp
cache: /home/t/.cache/myapp
dotdot: []
slash: []
empty: []
colon: []" ] && [ "$got2" = "config: /cfg/myapp data: /dat/myapp cache: /c/myapp " ]; then
    echo "PASS desktop_dirs"
else
    echo "FAIL desktop_dirs (got: $got | $got2)"
    fail=1
fi

exit $fail
