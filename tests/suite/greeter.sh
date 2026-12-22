#!/bin/sh
# the greeter package: prebuilt .so + vytobind binding (09_prebuilt_so needs it)
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/greeter.sh
. "$(dirname "$0")/_prelude.sh"

# --- prepare the greeter package: prebuilt .so + vytobind-generated binding ---
triple=linux-x64   # matches vyto_triple() on this CI/dev box
mkdir -p "examples/greeter/native/$triple"
so="examples/greeter/native/$triple/libgreeter.so"
if [ ! -f "$so" ] || [ examples/greeter/csrc/greeter.c -nt "$so" ]; then
    cc -shared -fPIC -O2 -Wl,-soname,libgreeter.so \
       -o "$so" examples/greeter/csrc/greeter.c || exit 1
fi
# Generated into tests/tmp and copied over only when it changed: the example
# needs examples/greeter/greeter.vt (gitignored, a build output), but a rewrite
# with identical bytes still bumps its mtime, and the suite must not move the
# mtime of anything a cache decision reads. See the UI cache wipe below.
./vytobind examples/greeter/csrc/greeter.h \
    --filter 'greeter_*' --filter 'GREET*' > tests/tmp/greeter.vt || exit 1
cmp -s tests/tmp/greeter.vt examples/greeter/greeter.vt ||
    cp tests/tmp/greeter.vt examples/greeter/greeter.vt || exit 1
if cmp -s tests/greeter.vt.expected tests/tmp/greeter.vt; then
    echo "PASS vytobind_greeter"
else
    echo "FAIL vytobind_greeter (binding differs from tests/greeter.vt.expected)"
    diff -u tests/greeter.vt.expected tests/tmp/greeter.vt | head -40
    fail=1
fi

exit $fail
