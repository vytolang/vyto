#!/bin/sh
# T? syntax, null receivers and derefs, is_release()
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/nulls.sh
. "$(dirname "$0")/_prelude.sh"

# --- T? syntax: every type position, and composition with generics ---
# Guards looks_like_type_args(): a missing T_QUESTION there breaks
# `ident<W?>(null)` while `new Box<W?>(null)` still works.
got=$(./vytoc run tests/fixtures/nullable_syntax.vt 2>&1)
want=$(printf 'fields 0\nf4 null\nlocal 3\nfree null\nvirtual 1\nmethod null\ngenerics 1\ncmp true')
if [ "$got" = "$want" ]; then
    echo "PASS nullable_syntax"
else
    echo "FAIL nullable_syntax"
    echo "  got: $got"
    fail=1
fi

# --- null receivers panic instead of segfaulting, in debug AND release ---
# Each of these was a bare segfault. The array cases are the subtle one: the
# bounds check existed but `((T*)a->data)[vt_arr_ati(...)]` loaded `->data`
# before the subscript ran, so a null array faulted before the check could.
for mode in "" "--release"; do
    tag=$([ -z "$mode" ] && echo debug || echo release)
    for case in str:to_upper arr_read:index arr_write:index arr_compound:index \
                closure:"a function call"; do
        c=${case%%:*}; want=${case#*:}
        got=$(./vytoc run tests/fixtures/null_recv_traps.vt $mode -- "$c" 2>&1)
        if echo "$got" | grep -q "panic: .*$want"; then
            echo "PASS null_recv_${c}_${tag}"
        else
            echo "FAIL null_recv_${c}_${tag} (expected a panic naming '$want', got: $got)"
            fail=1
        fi
    done
done

# --- null deref: named panic in debug, check compiled out in --release ---
# Covers the deliberate hole in the weak rule (docs/memory.md §3): a
# possibly-null reference may be passed along, so the checker cannot catch this.
got=$(./vytoc run tests/fixtures/null_deref_trap.vt 2>&1)
if echo "$got" | grep -q "null reference dereferenced"; then
    echo "PASS null_deref_trap_debug"
else
    echo "FAIL null_deref_trap_debug (expected a panic, got: $got)"
    fail=1
fi
# In --release the guard is gone: assert the emitted C carries no vt_ck_ptr,
# rather than running it — an unguarded null deref is a segfault, not an output.
rm -rf tests/fixtures/.vyto-cache/null_deref_trap   # its own entry only: other cases build fixtures meanwhile
./vytoc build tests/fixtures/null_deref_trap.vt --release >/dev/null 2>&1
nd=tests/fixtures/.vyto-cache/null_deref_trap/mod_null_deref_trap.c
if [ -f "$nd" ] && ! grep -q "vt_ck_ptr" "$nd"; then
    echo "PASS null_deref_release_unchecked"
else
    echo "FAIL null_deref_release_unchecked (vt_ck_ptr survived --release)"
    fail=1
fi
rm -rf tests/fixtures/.vyto-cache/null_deref_trap

# --- is_release(): false in debug, true under --release ---
# Apps use it to drop test-only overrides from what ships (SpeccalPOS's fake
# M-Pesa and Digitax URLs), so a wrong answer in either mode is a hole or a
# broken test suite. Both runs share one cache dir on purpose: the debug and
# release objects must not be mistaken for each other.
rm -rf tests/fixtures/.vyto-cache/is_release
got_d=$(./vytoc run tests/fixtures/is_release.vt 2>&1)
got_r=$(./vytoc run tests/fixtures/is_release.vt --release 2>&1)
got_d2=$(./vytoc run tests/fixtures/is_release.vt 2>&1)
if [ "$got_d" = "debug" ] && [ "$got_r" = "release" ] && [ "$got_d2" = "debug" ]; then
    echo "PASS is_release_modes"
else
    echo "FAIL is_release_modes (debug: $got_d, release: $got_r, debug again: $got_d2)"
    fail=1
fi
rm -rf tests/fixtures/.vyto-cache/is_release

exit $fail
