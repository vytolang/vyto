#!/bin/sh
# vyto/anim, vyto/os/reactor, Window.add_poll_fd
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/reactor.sh
. "$(dirname "$0")/_prelude.sh"

# --- vyto/anim + vyto/geom/path: pure-Vyto animation clock & path flatten
#     (no blend2d — always runs) ---
got=$(./vytoc run tests/fixtures/anim_clock.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/anim_clock.expected)" ]; then
    echo "PASS anim_clock"
else
    echo "FAIL anim_clock"
    echo "--- expected ---"; cat tests/fixtures/anim_clock.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/os/reactor: the loop shape vyto/net/server runs on ---
#
# The gate that says the extracted reactor could carry that server before one
# line of it is refactored: accept-drain, fd-indexed dispatch, retire-on-false,
# POLL_WRITE arm/disarm, and the idle sweep, all against the public API.
#
# spurious_write=0 is the assertion that matters. A socket is almost always
# writable, so a POLL_WRITE left armed fires on every wakeup and spins the loop
# at 100% CPU (server.vt:2002-2011). Fault-injected to confirm the check is not
# vacuous: deleting the disarm makes it report 53, not 0.
got=$(./vytoc run tests/fixtures/reactor_server_shape.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/reactor_server_shape.expected)" ]; then
    echo "PASS reactor_server_shape"
else
    echo "FAIL reactor_server_shape"
    echo "--- expected ---"; cat tests/fixtures/reactor_server_shape.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- a streamed response body, under the REACTOR ---
#
# 91_server covers the framing on the BLOCKING path. The two paths write a
# stream through entirely different code, and a fault injected into the
# reactor's terminator left all of 91_server green -- which is what this exists
# to catch.
#
# WRAPPED IN timeout, deliberately. Removing the rule that judges a streaming
# connection on its own deadline gets it swept mid-body, and the client then
# waits forever for bytes that stop arriving: the failure is a HANG, not a red
# assertion. A CI job without the wrapper would stall instead of reporting.
got=$(timeout 60 ./vytoc run tests/fixtures/server_stream_reactor.vt 2>&1)
rc=$?
if [ "$rc" -eq 124 ]; then
    echo "FAIL server_stream_reactor (TIMED OUT -- a stream was swept mid-body?)"
    fail=1
elif [ "$got" = "$(cat tests/fixtures/server_stream_reactor.expected)" ]; then
    echo "PASS server_stream_reactor"
else
    echo "FAIL server_stream_reactor"
    echo "--- expected ---"; cat tests/fixtures/server_stream_reactor.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/os/reactor: the self-pipe wakeup and signal routing ---
got=$(./vytoc run tests/fixtures/reactor_wakeup.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/reactor_wakeup.expected)" ]; then
    echo "PASS reactor_wakeup"
else
    echo "FAIL reactor_wakeup"
    echo "--- expected ---"; cat tests/fixtures/reactor_wakeup.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/os/reactor: EINTR — a signal while blocked in epoll_wait ---
#
# Needs a REAL external signal: raise(3) from a timer runs after wait() has
# already returned and never produces the EINTR this covers. So the binary is
# built, backgrounded, and signalled from here.
#
# Before the fix in socket_shim.c, the first signal a process received killed
# its event loop silently (exit 0). Reverting that arm makes this print
# got=0 / survived_eintr=false.
if ./vytoc build tests/fixtures/reactor_eintr.vt \
        -o tests/tmp/reactor_eintr >/dev/null 2>&1; then
    tests/tmp/reactor_eintr > tests/tmp/reactor_eintr.out 2>&1 &
    eintr_pid=$!
    # Let it reach run() and block. The guard timer is 10s, so this is ample.
    sleep 2
    kill -USR1 "$eintr_pid" 2>/dev/null
    sleep 1
    kill -USR1 "$eintr_pid" 2>/dev/null
    wait "$eintr_pid" 2>/dev/null
    got=$(cat tests/tmp/reactor_eintr.out 2>/dev/null)
    if [ "$got" = "$(cat tests/fixtures/reactor_eintr.expected)" ]; then
        echo "PASS reactor_eintr"
    else
        echo "FAIL reactor_eintr"
        echo "--- expected ---"; cat tests/fixtures/reactor_eintr.expected
        echo "--- got ---"; printf '%s\n' "$got"
        fail=1
    fi
else
    echo "FAIL reactor_eintr (build)"
    fail=1
fi

# --- vyto/os/reactor: a window and sockets from one loop (phase 4) ---
#
# Both arrangements: the fd path (X11 exposes the display socket, so the window
# is just another watched fd) and the waiter path (Win32/Android have no
# descriptor, so the WINDOW owns the blocking call and the reactor sweeps its
# fds afterwards at zero timeout).
#
# Run under VS_HEADLESS, like every other surface-touching test here: CI has no
# X server at all, and Surface.init panics rather than degrading (surface.vt:228).
# The assertions are written to hold on either backend, so running it headless
# costs no coverage of the branch that matters — the waiter path is the one
# headless takes, and it is also the one Win32 and Android take, neither of
# which this suite can reach.
got=$(VS_HEADLESS=1 VS_EVENTS=/dev/null ./vytoc run tests/fixtures/reactor_surface.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/reactor_surface.expected)" ]; then
    echo "PASS reactor_surface"
else
    echo "FAIL reactor_surface"
    echo "--- expected ---"; cat tests/fixtures/reactor_surface.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/ui: Window.add_poll_fd waits on outside work, does not poll for it ---
#
# add_poll_source dropped the loop to a 16ms wait for as long as any source was
# registered — ~60 wakeups a second whether or not anything was happening.
# add_poll_fd carries the descriptor, so where the backend can wait on it (X11)
# the loop blocks on the window and the fd together. Measured on this machine:
# 61 turns/sec before, 4 after, with 0ms latency when the work does land.
#
# Run under VS_HEADLESS: CI has no X server, and Surface.init panics rather
# than degrading. Headless reports canWaitFds() false and takes the old 16ms
# fallback, so what this asserts there is that add_poll_fd is CORRECT on a
# backend that cannot wait on descriptors — the Win32/Android case. The
# waiting itself is verified on X11 by hand; see MODULES.md for the numbers.
got=$(VS_HEADLESS=1 VS_EVENTS=/dev/null ./vytoc run tests/fixtures/ui_poll_fd.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/ui_poll_fd.expected)" ]; then
    echo "PASS ui_poll_fd"
else
    echo "FAIL ui_poll_fd"
    echo "--- expected ---"; cat tests/fixtures/ui_poll_fd.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

exit $fail
