#!/bin/sh
# vyto/regex and vyto/validator
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/regex.sh
. "$(dirname "$0")/_prelude.sh"

# --- vyto/regex: PCRE2 through the shim — groups, named groups, the zero-width
#     findAll step, embedded NULs, invalid UTF-8, replace's grow-and-retry, and
#     a hostile pattern hitting the match limit instead of hanging.
#     Deliberately NOT gated on anything: PCRE2 is vendored under
#     lib/vyto/regex/native/src/pcre2/ and built from source, so unlike the gfx
#     block below this can never legitimately skip. The fixture's output is
#     identical with JIT on and off, so it also holds where sljit has no
#     backend ---
got=$(./vytoc run tests/fixtures/regex_match.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/regex_match.expected)" ]; then
    echo "PASS regex_match"
else
    echo "FAIL regex_match"
    echo "--- expected ---"; cat tests/fixtures/regex_match.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/regex: the same fixture with the JIT forced off. Guards the
#     interpreter fallback that a hardened runtime, a TCC build and every
#     unsupported architecture rely on ---
got=$(VYTO_REGEX_JIT=0 ./vytoc run tests/fixtures/regex_match.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/regex_match.expected)" ]; then
    echo "PASS regex_match_nojit"
else
    echo "FAIL regex_match_nojit"
    echo "--- expected ---"; cat tests/fixtures/regex_match.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/validator: the coercion chain changing the type of the check, the
#     short-circuit that keeps one failing value to one error, characters vs
#     bytes in the length rules, required vs optional, every format predicate,
#     and both custom-rule forms ---
got=$(./vytoc run tests/fixtures/validator.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/validator.expected)" ]; then
    echo "PASS validator"
else
    echo "FAIL validator"
    echo "--- expected ---"; cat tests/fixtures/validator.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/validator: the core must NOT drag in vyto/regex. The three rules that
#     need a regex engine live in vyto/validator/pattern precisely so a program
#     doing length and range checks doesn't compile 30 PCRE2 translation units.
#     Build a core-only program into a scratch cache and prove no regex object
#     was produced for it ---
rm -rf tests/tmp/valcore
mkdir -p tests/tmp/valcore
cat > tests/tmp/valcore/core.vt <<'VTEOF'
import { validation } from "vyto/validator";
fn main() { let v = validation(); v.check("hi").required().minChars(2); print(v.ok()); }
VTEOF
if VYTO_OBJ_CACHE=tests/tmp/valcore/obj ./vytoc build tests/tmp/valcore/core.vt \
        -o tests/tmp/valcore/core >/dev/null 2>&1; then
    if grep -rl vregex tests/tmp/valcore/obj >/dev/null 2>&1; then
        echo "FAIL validator_no_regex (core pulled in PCRE2)"
        fail=1
    else
        echo "PASS validator_no_regex"
    fi
else
    echo "FAIL validator_no_regex (build failed)"
    fail=1
fi

# --- vyto/regex: the convenience layer — the four match walkers agreeing on a
#     zero-width pattern, rx_quote round-tripping every metacharacter,
#     fullMatch's \z beating a trailing newline, expand's template syntax, the
#     flags default on every rx_*, and the two validators ---
got=$(./vytoc run tests/fixtures/regex_extra.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/regex_extra.expected)" ]; then
    echo "PASS regex_extra"
else
    echo "FAIL regex_extra"
    echo "--- expected ---"; cat tests/fixtures/regex_extra.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/regex: the convenience layer with the JIT forced off ---
got=$(VYTO_REGEX_JIT=0 ./vytoc run tests/fixtures/regex_extra.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/regex_extra.expected)" ]; then
    echo "PASS regex_extra_nojit"
else
    echo "FAIL regex_extra_nojit"
    echo "--- expected ---"; cat tests/fixtures/regex_extra.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

exit $fail
