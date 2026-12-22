#!/bin/sh
# vyto/regex and vyto/validator
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/regex.sh
. "$(dirname "$0")/_prelude.sh"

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

exit $fail
