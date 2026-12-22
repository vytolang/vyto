#!/bin/sh
# vyto/desktop/notify over D-Bus, against a fake server
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/notify.sh
. "$(dirname "$0")/_prelude.sh"

# --- vyto/desktop/notify over D-Bus, against a fake notification server ---
# tests/fixtures/desktop/fake_notifyd.py owns org.freedesktop.Notifications on
# a private bus (dbus-run-session) and logs every typed argument it receives,
# so the golden is what really crossed D-Bus: urgency, suppress-sound, the
# server id a replace carries, the close. It holds each reply back 400 ms the
# way GNOME 42 does (2.5-6 s), and the fixture asserts no call waited for one.
# Run twice: a plain server, and one advertising body-markup, which must get
# & < > escaped. Needs dbus-run-session and python3-gi; SKIPs without them.
if command -v dbus-run-session >/dev/null 2>&1 && python3 -c 'from gi.repository import Gio' 2>/dev/null; then
    ./vytoc build tests/fixtures/notify_demo.vt -o tests/tmp/notify_demo >/dev/null 2>&1
    for nm in plain markup; do
        nd=$(pwd)/tests/tmp/notify_$nm; rm -rf "$nd"; mkdir -p "$nd"
        mk=0; [ "$nm" = markup ] && mk=1
        # The server is stopped once its log is as long as the golden, not
        # after a guessed half second: a loaded machine logs late.
        FAKE_DIR=$nd FAKE_MARKUP=$mk FAKE_DELAY_MS=400 FAKE_WANT=tests/fixtures/notify_dbus_$nm.expected \
        dbus-run-session -- sh -c '
            python3 tests/fixtures/desktop/fake_notifyd.py & fp=$!
            for _ in $(seq 200); do [ -e "$FAKE_DIR/ready" ] && break; sleep 0.05; done
            ./tests/tmp/notify_demo > "$FAKE_DIR/out" 2>&1
            n=$(wc -l < "$FAKE_WANT")
            for _ in $(seq 200); do
                [ "$(cat "$FAKE_DIR/notify.log" 2>/dev/null | wc -l)" -ge "$n" ] && break; sleep 0.05
            done
            kill $fp' >/dev/null 2>&1
        if [ "$(cat "$nd/out" 2>/dev/null)" = "$(cat tests/fixtures/notify_demo.expected)" ] &&
           [ "$(cat "$nd/notify.log" 2>/dev/null)" = "$(cat tests/fixtures/notify_dbus_$nm.expected)" ]; then
            echo "PASS notify_dbus_$nm"
        else
            echo "FAIL notify_dbus_$nm"
            diff tests/fixtures/notify_demo.expected "$nd/out" | head -10
            diff tests/fixtures/notify_dbus_$nm.expected "$nd/notify.log" | head -10
            fail=1
        fi
    done
else
    echo "SKIP notify_dbus (needs dbus-run-session and python3-gi)"
fi
# No session bus at all, and VYTO_NOTIFY=off: unavailable, every call 0/false,
# and no libdbus autolaunch of a bus nobody asked for.
for how in nobus off; do
    if [ "$how" = nobus ]; then
        got=$(env -u DBUS_SESSION_BUS_ADDRESS -u XDG_RUNTIME_DIR ./vytoc run tests/fixtures/notify_demo.vt 2>&1)
    else
        got=$(VYTO_NOTIFY=off ./vytoc run tests/fixtures/notify_demo.vt 2>&1)
    fi
    if [ "$got" = "$(cat tests/fixtures/notify_off.expected)" ]; then
        echo "PASS notify_$how"
    else
        echo "FAIL notify_$how"
        echo "$got" | diff tests/fixtures/notify_off.expected - | head -10
        fail=1
    fi
done

exit $fail
