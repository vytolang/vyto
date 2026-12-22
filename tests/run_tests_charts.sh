#!/bin/sh
# The vyto/ui/chart golden tests alone (make test-charts). They are part of
# `make test` too; this runs just them, through the same plan and runner.
#
# Run this while working on lib/vyto/ui/chart.vt.
exec sh "$(dirname "$0")/run_tests.sh" --only 'ui_*_chart_*' "$@"
