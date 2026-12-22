#!/bin/sh
# The vyto/mobile/android/ui golden tests alone (make test-mobile). They are
# part of `make test` too; this runs just them, through the same plan and runner.
#
# Run this while working on lib/vyto/mobile/android/ui.vt.
exec sh "$(dirname "$0")/run_tests.sh" --only 'ui_*_mobile_*' "$@"
