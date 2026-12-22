#!/bin/sh
# weak narrowing, and integer overflow in debug and --release
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/overflow.sh
. "$(dirname "$0")/_prelude.sh"

# --- weak loads are optional: every narrowing shape compiles and runs ---
# The negative half is tests/errors/weak_deref*.vt. This is the half that has to
# keep working: a rule nobody can satisfy is worse than no rule.
got=$(./vytoc run tests/fixtures/weak_narrow.vt 2>&1)
if [ "$got" = "$(printf 'unset -1 -1\nset 7 14 7 7 7 7 7 7')" ]; then
    echo "PASS weak_narrowing"
else
    echo "FAIL weak_narrowing"
    echo "  got: $got"
    fail=1
fi

# --- integer overflow: checked (traps) in debug; --release is plain C, where
#     signed overflow is UB, so the wrap is only asserted under -fwrapv (the
#     documented opt-in). It used to be asserted under bare --release, which
#     passed only because gcc happens to lower this one expression as a wrap ---
got=$(./vytoc run tests/fixtures/overflow_trap.vt 2>&1)
if echo "$got" | grep -q "integer overflow in '+'"; then
    echo "PASS overflow_trap_debug"
else
    echo "FAIL overflow_trap_debug (expected a panic, got: $got)"
    fail=1
fi
# Built release WITHOUT -fwrapv first, then with it and no --clean. Module
# objects used to be keyed on release/debug only, so the second build reused the
# first's objects and the flag silently never reached user code — docs told
# people to add --clean. The compile command is part of an object's key now, so
# the -fwrapv build has to compile the module itself: asserted on the --verbose
# command line, not only on the result, because gcc -O2 may happen to wrap
# without the flag and the output alone would then prove nothing (measured:
# it does, with the key fault-injected). The private VYTO_OBJ_CACHE starts
# empty every run, so the plain build's object is the only one a broken key
# could hand back — in the shared cache, last run's -fwrapv object would be
# found and nothing would compile even when everything is right.
wrapv_dir=tests/tmp/wrapv
rm -rf "$wrapv_dir"
mkdir -p "$wrapv_dir"
cp tests/fixtures/overflow_trap.vt "$wrapv_dir/"
VYTO_OBJ_CACHE="$wrapv_dir/obj" ./vytoc build "$wrapv_dir/overflow_trap.vt" --release \
    -o "$wrapv_dir/plain" >/dev/null 2>&1
log=$(VYTO_OBJ_CACHE="$wrapv_dir/obj" ./vytoc build "$wrapv_dir/overflow_trap.vt" --release \
          --cc "cc -fwrapv" --verbose -o "$wrapv_dir/wrapv" 2>&1)
got=$("$wrapv_dir/wrapv" 2>&1)
if echo "$got" | grep -q -- "-9223372036854775808" &&
   echo "$log" | grep -q -- "-fwrapv.* -c -o .*mod_overflow_trap\.c$"; then
    echo "PASS overflow_wrap_release"
else
    echo "FAIL overflow_wrap_release (-fwrapv did not reach the module object, or no wrap: $got)"
    fail=1
fi

exit $fail
