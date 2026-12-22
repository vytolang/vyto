#!/bin/sh
# /proc reads, WinManifest, Window.set_icon
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/win_manifest.sh
. "$(dirname "$0")/_prelude.sh"

# --- readfile/readlines on a growable /proc file (size 0 by stat) ---
if [ -r /proc/self/status ]; then
    got=$(./vytoc run tests/fixtures/proc_read.vt 2>&1)
    if [ "$got" = "ok" ]; then
        echo "PASS proc_read"
    else
        echo "FAIL proc_read (got: $got)"
        fail=1
    fi
fi

# --- Window.set_icon reaches the surface and is a safe no-op headless ---
got=$(VS_HEADLESS=1 ./vytoc run tests/fixtures/set_icon_headless.vt 2>&1)
if [ "$got" = "set_icon ok" ]; then
    echo "PASS set_icon_headless"
else
    echo "FAIL set_icon_headless (got: $got)"
    fail=1
fi

exit $fail
