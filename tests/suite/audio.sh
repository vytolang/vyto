#!/bin/sh
# vyto/media/audio on miniaudio's null backend, and with none
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/audio.sh
. "$(dirname "$0")/_prelude.sh"

# --- vyto/media/audio against miniaudio's null backend, and with none ---
# VYTO_AUDIO=null is a device that consumes samples at real-time pace and plays
# nothing, so the whole ring path (backpressure, partial frames, start/stop,
# framesPlayed, capture) runs with no sound card. VYTO_AUDIO=off is the machine
# with no sound card: available() false and every open null, never a panic.
# null must never be picked unasked; that is what makes the off case honest.
for m in null off; do
    got=$(VYTO_AUDIO=$m ./vytoc run tests/fixtures/audio_null.vt 2>&1)
    if [ "$got" = "$(cat tests/fixtures/audio_$m.expected)" ]; then
        echo "PASS audio_$m"
    else
        echo "FAIL audio_$m"
        echo "$got" | diff tests/fixtures/audio_$m.expected - | head -20
        fail=1
    fi
done
# tests/win/cue_demo.vt is the hand-run listening test for Windows; its --auto
# mode is staged by run_tests_win.sh. Run it here too so it cannot rot.
got=$(VYTO_AUDIO=null ./vytoc run tests/win/cue_demo.vt -- --auto 2>&1)
if echo "$got" | grep -qx "ALL PASS"; then
    echo "PASS cue_demo_auto"
else
    echo "FAIL cue_demo_auto"
    echo "$got" | grep -v "^PASS" | head -10
    fail=1
fi
# vyto/media/audio/cue, the fire-and-forget mixer, on the same two backends:
# replay restarts rather than stacks, eight voices then refusal, stop_all,
# dropping a Cue mid-sound, WAV parsing and resampling (22.05 kHz stereo in,
# 48 kHz mono out), and with no device every play false and nothing else.
for m in null off; do
    got=$(VYTO_AUDIO=$m ./vytoc run tests/fixtures/audio_cue.vt 2>&1)
    if [ "$got" = "$(cat tests/fixtures/audio_cue_$m.expected)" ]; then
        echo "PASS audio_cue_$m"
    else
        echo "FAIL audio_cue_$m"
        echo "$got" | diff tests/fixtures/audio_cue_$m.expected - | head -20
        fail=1
    fi
done

exit $fail
