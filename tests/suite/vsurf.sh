#!/bin/sh
# the vyto/surface binding matches vytobind's output
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/vsurf.sh
. "$(dirname "$0")/_prelude.sh"

# --- vyto/surface binding: regenerate with vytobind, golden-check ---
#
# Generated into tests/tmp, never into lib/. This used to write
# lib/vyto/surface/vsurf.vt in place — identical bytes, new mtime — a few
# sections before the UI cache guard below, which wipes tests/ui/.vyto-cache
# when anything under lib/ is newer than its stamp. So every run started the UI
# section cold: measured at ~80 s of a 244 s run, on a tree where nothing had
# changed. (That guard is gone too, now that module objects are content-keyed.)
# The checked-in copy is compared instead of overwritten, and
# suite_left_sources_alone at the end of this file keeps tests out of lib/.
./vytobind lib/vyto/surface/native/src/vsurf.h \
    --lib X11@linux --lib dl@linux --lib X11@macos \
    --lib gdi32@windows --lib user32@windows --lib imm32@windows \
    --filter 'vs_*' --filter 'VS_*' > tests/tmp/vsurf.vt || exit 1
if ! cmp -s tests/vsurf.vt.expected tests/tmp/vsurf.vt; then
    echo "FAIL vytobind_vsurf (binding differs from tests/vsurf.vt.expected)"
    diff -u tests/vsurf.vt.expected tests/tmp/vsurf.vt | head -30
    fail=1
elif ! cmp -s tests/tmp/vsurf.vt lib/vyto/surface/vsurf.vt; then
    echo "FAIL vytobind_vsurf (lib/vyto/surface/vsurf.vt is not the vytobind output;"
    echo "  the fresh one is tests/tmp/vsurf.vt — copy it over the checked-in file)"
    fail=1
else
    echo "PASS vytobind_vsurf"
fi

exit $fail
