#!/bin/sh
# vyto/desktop/print against fake CUPS tools
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/print.sh
. "$(dirname "$0")/_prelude.sh"

# --- vyto/desktop/print: CUPS's lpstat/lp/cancel as fakes ---
# fake_cups.sh logs each argv element and replays canned answers, so the
# exact command lines and the parsing of every answer are checked against a
# golden. The hostile title is the shell-injection check (one argument, and
# no `pwned`); the temp file the bytes travel in must be gone afterwards;
# the hung lpstat must be given up on.
pc=tests/tmp/print_cli; rm -rf "$pc"; mkdir -p "$pc/bin" "$pc/tmp"
for p in lp lpstat cancel; do cp tests/fixtures/print/fake_cups.sh "$pc/bin/$p"; done
got=$(cd "$pc" && FAKE_DIR=$(pwd) VYTO_PRINT_BIN_DIR=$(pwd)/bin TMPDIR=$(pwd)/tmp \
      ../../../vytoc run ../../../tests/fixtures/print_cli.vt 2>&1
      echo "--- argv log ---"
      sed 's|/vyto-print-[A-Za-z0-9]*|/vyto-print-XXXXXX|; s|'"$(pwd)"'|<dir>|' log)
if [ "$got" = "$(cat tests/fixtures/print_cli.expected)" ] && [ ! -e "$pc/pwned" ] &&
   [ -z "$(ls "$pc/tmp")" ]; then
    echo "PASS print_cli"
else
    echo "FAIL print_cli"
    echo "$got" | diff tests/fixtures/print_cli.expected - | head -20
    ls "$pc/tmp"
    fail=1
fi
# Freestanding, as for vyto/desktop below
if ./vytoc build tests/fixtures/print_freestanding.vt --freestanding --cc gcc \
        -o examples/.vyto-cache/libprint_fs.a >/dev/null 2>&1; then
    pobj=$(nm -A examples/.vyto-cache/libprint_fs.a 2>/dev/null \
        | awk '/ T vprint_available$/ { split($1, a, ":"); print a[2]; exit }')
    pund=$(nm -A examples/.vyto-cache/libprint_fs.a 2>/dev/null | grep -c ":$pobj: *U ")
    if [ -n "$pobj" ] && [ "$pund" -eq 0 ]; then
        echo "PASS freestanding_print_stub"
    else
        echo "FAIL freestanding_print_stub (shim object '$pobj' has $pund undefined symbols)"
        fail=1
    fi
else
    echo "FAIL freestanding_print_stub (vyto/desktop/print's stub arm does not build freestanding)"
    fail=1
fi
# Freestanding: the stub arm must build with no libc, and its object must
# reference nothing external (nm, not the exit status — see d2d above).
if ./vytoc build tests/fixtures/desktop_freestanding.vt --freestanding --cc gcc \
        -o examples/.vyto-cache/libdesk_fs.a >/dev/null 2>&1; then
    dobj=$(nm -A examples/.vyto-cache/libdesk_fs.a 2>/dev/null \
        | awk '/ T vdesk_available$/ { split($1, a, ":"); print a[2]; exit }')
    dund=$(nm -A examples/.vyto-cache/libdesk_fs.a 2>/dev/null | grep -c ":$dobj: *U ")
    if [ -n "$dobj" ] && [ "$dund" -eq 0 ]; then
        echo "PASS freestanding_desktop_stub"
    else
        echo "FAIL freestanding_desktop_stub (shim object '$dobj' has $dund undefined symbols)"
        fail=1
    fi
else
    echo "FAIL freestanding_desktop_stub (vyto/desktop's stub arm does not build freestanding)"
    fail=1
fi
# And for vyto/compress, whose vendored zlib is built on an allocator — there is
# nothing to degrade to, so the wrapper TUs compile to nothing under VT_NO_LIBC
# and zlib_shim.c's stub arm answers instead. Without that guard, merely
# importing vyto/compress would break any freestanding build.
if ./vytoc build tests/fixtures/compress_freestanding.vt --freestanding --cc gcc \
        -o examples/.vyto-cache/libcompress_fs.a >/dev/null 2>&1; then
    echo "PASS freestanding_compress_stub"
else
    echo "FAIL freestanding_compress_stub (vyto/compress's VT_NO_LIBC arm does not build)"
    fail=1
fi
# And for vyto/terminal, whose shim includes <termios.h>, <sys/ioctl.h> and
# <poll.h> on the POSIX arm — three hosted headers that would break the
# freestanding build of anything importing the package. The stub arm reports
# "not a terminal", which is a state the hosted arms reach too (under a pipe),
# so terminal.vt needs no platform conditional and this degrades to the same
# path examples/100_terminal.vt already covers.
#
# This one also checks the SYMBOLS, not just the exit status, and the extra
# check is not belt-and-braces. Fault injection showed that bypassing the
# VT_NO_LIBC guard still builds green: the output is an ARCHIVE, and `ar` never
# resolves anything, so the POSIX arm's undefined tcgetattr/poll/ioctl sit in
# the .a unnoticed. An exit-status-only check here proves only that the
# compiler ran. Asserting that no hosted-libc symbol survived is what actually
# tests the stub arm.
if ./vytoc build tests/fixtures/terminal_freestanding.vt --freestanding --cc gcc \
        -o examples/.vyto-cache/libterm_fs.a >/dev/null 2>&1; then
    if nm examples/.vyto-cache/libterm_fs.a 2>/dev/null \
            | grep -qE '^ +U (tcgetattr|tcsetattr|poll|ioctl)$'; then
        echo "FAIL freestanding_terminal_stub (POSIX arm compiled; VT_NO_LIBC guard bypassed)"
        fail=1
    else
        echo "PASS freestanding_terminal_stub"
    fi
else
    echo "FAIL freestanding_terminal_stub (vyto/terminal's VT_NO_LIBC arm does not build)"
    fail=1
fi
# Does vyto/terminal put the terminal back when the process is KILLED? Raw mode
# turns off echo, so a program that dies without restoring leaves the user
# typing blind into a shell that shows nothing back.
#
# Three exit paths, each of which was found broken by measurement in this order:
# deinit misses panic() (exit(101) unwinds nothing), atexit misses Ctrl+C
# (SIGINT runs no atexit handlers), and Ctrl+C is how people actually quit an
# interactive program. A regression is invisible in every other test — the
# program still works — until a user presses Ctrl+C.
#
# Needs a pty, since the state under test is a dead process's terminal, so it is
# a Python helper. Skipped where python3 is absent rather than failing the suite.
if command -v python3 >/dev/null 2>&1; then
    if python3 tests/terminal_signal_check.py; then
        :
    else
        fail=1
    fi
else
    echo "SKIP terminal_signal_check (no python3)"
fi
# Every extern "C" binding must agree with its shim on integer width on every
# target. C `long` is 64-bit here and 32-bit on Windows (LLP64), so a shim
# returning `long` to a Vyto `i64` passes every Linux test and returns
# 4294967295 for -1 on Windows. 153 such bindings shipped and were found only
# by running the suite on a real Windows 7 box; a Linux build cannot show it,
# so this compares the declarations instead.
if command -v python3 >/dev/null 2>&1; then
    if out=$(python3 tests/ffi_width_check.py 2>&1); then
        echo "PASS ffi_width_check (${out##*: })"
    else
        echo "FAIL ffi_width_check"
        echo "$out"
        fail=1
    fi
else
    echo "SKIP ffi_width_check (no python3)"
fi
# vyto/db is pure Vyto and must stay freestanding-safe; its SQLite subpackage is
# the one part that is not, so db_shim.c carries a VT_NO_LIBC arm that drops the
# whole library and returns failure sentinels. Both halves are checked because
# only the second one can rot silently.
#
# NOTE: do NOT extend this to vyto/db/pgsql. That driver reaches the network
# through vyto/net/socket, whose socket_shim.c has no VT_NO_LIBC arm at all, so
# a freestanding build of anything importing it cannot link. That is expected,
# not a regression: the fixture below imports vyto/db and no driver, which is
# exactly the surface that has to stay freestanding. Adding such a check would
# cost an afternoon and prove nothing.
if ./vytoc build tests/fixtures/db_nodriver.vt --freestanding --cc gcc \
        -o examples/.vyto-cache/libdb_fs.a >/dev/null 2>&1; then
    echo "PASS freestanding_db"
else
    echo "FAIL freestanding_db (vyto/db no longer builds freestanding)"
    fail=1
fi

exit $fail
