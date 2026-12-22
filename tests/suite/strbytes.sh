#!/bin/sh
# strbytes bounds: in range it works, out of range it panics, debug and release
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/strbytes.sh
. "$(dirname "$0")/_prelude.sh"

want_ok=$(printf 'n=0: 0\nn=len: 5, NUL kept: true\n[1,4): 3 bytes, starts B, ends D\n[5,5): 0\n[0,5) same as n=5: true\nempty array: 0\nsurvived ok')
for mode in "" "--release"; do
    tag=$([ -z "$mode" ] && echo debug || echo release)
    got=$(./vytoc run tests/fixtures/strbytes_bounds.vt $mode -- ok 2>&1)
    if [ "$got" = "$want_ok" ]; then
        echo "PASS strbytes_in_range_${tag}"
    else
        echo "FAIL strbytes_in_range_${tag}"
        echo "  got: $got"
        fail=1
    fi
    # Each was a silent out-of-bounds read or a negative-length string.
    for case in past_end:"[0, 6) out of bounds (len 5)" negative:"[0, -1) out of bounds" \
                range_past:"[2, 6) out of bounds" range_reversed:"[3, 1) out of bounds" \
                range_negative:"[-1, 2) out of bounds"; do
        c=${case%%:*}; want=${case#*:}
        got=$(./vytoc run tests/fixtures/strbytes_bounds.vt $mode -- "$c" 2>&1)
        if echo "$got" | grep -qF "panic: strbytes $want" && ! echo "$got" | grep -q "survived"; then
            echo "PASS strbytes_${c}_${tag}"
        else
            echo "FAIL strbytes_${c}_${tag} (expected a panic naming '$want', got: $got)"
            fail=1
        fi
    done
done
exit ${fail:-0}
