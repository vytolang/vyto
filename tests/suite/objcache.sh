#!/bin/sh
# object keys, concurrent builds, the no-cache fallback
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/objcache.sh
. "$(dirname "$0")/_prelude.sh"

# --- module objects are keyed on the headers they include, transitively ---
#
# A struct gains a leading field in util.vt. main.vt's emitted C is
# byte-identical before and after — only mod_util.h moves — so an object key
# that ignored included headers would link main's old object, compiled against
# the old layout, and `p.x` would read the new leading field: "direct=7".
# Asserts both the output and that main was really recompiled. Fault-injected
# (headers dropped from the key) to confirm it fails. A private, empty object
# cache, so a previous run's objects cannot satisfy either build.
mk_dir=tests/tmp/modkey
rm -rf "$mk_dir"; mkdir -p "$mk_dir"
cat > "$mk_dir/util.vt" <<'MKEOF'
struct P { x: int; }
fn make(v: int): P { return P(v); }
fn show(p: P): string { return "x=" + str(p.x); }
MKEOF
cat > "$mk_dir/main.vt" <<'MKEOF'
import { P, make, show } from "util";
fn main() { let p = make(41); print(show(p) + " direct=" + str(p.x)); }
MKEOF
got1=$(VYTO_OBJ_CACHE="$mk_dir/obj" ./vytoc run "$mk_dir/main.vt" 2>&1)
cp "$mk_dir/.vyto-cache/main/mod_main.c" "$mk_dir/main_before.c" 2>/dev/null
sed 's/struct P { x: int; }/struct P { pad: int; x: int; }/; s/return P(v);/return P(7, v);/' \
    "$mk_dir/util.vt" > "$mk_dir/util.new" && mv "$mk_dir/util.new" "$mk_dir/util.vt"
log=$(VYTO_OBJ_CACHE="$mk_dir/obj" ./vytoc build "$mk_dir/main.vt" --verbose -o "$mk_dir/app" 2>&1)
got2=$("$mk_dir/app" 2>&1)
if [ "$got1" = "x=41 direct=41" ] && [ "$got2" = "x=41 direct=41" ] &&
   cmp -s "$mk_dir/main_before.c" "$mk_dir/.vyto-cache/main/mod_main.c" &&
   echo "$log" | grep -q " -c -o .*mod_main\.c$"; then
    echo "PASS module_key_follows_headers"
else
    echo "FAIL module_key_follows_headers (before: $got1; after a header-only change: $got2)"
    cmp -s "$mk_dir/main_before.c" "$mk_dir/.vyto-cache/main/mod_main.c" ||
        echo "  mod_main.c changed too, so this no longer isolates the header"
    fail=1
fi
rm -rf "$mk_dir"

# --- no shared cache: a shim restored with its OLD mtime must not stay stale ---
#
# With VYTO_OBJ_CACHE=off (or no writable shared cache) objects used to fall back
# to newest-mtime rules. Inject a change into a package shim, build, then put the
# original back with its original mtime (cp -p; git does the same on some
# checkouts): the source is now OLDER than the injected object, so the mtime rule
# kept linking the injected one — reproduced as "val=2" before the fallback was
# keyed by content like the shared cache.
sf_dir=tests/tmp/shimfallback
rm -rf "$sf_dir"; mkdir -p "$sf_dir/pk/native/src"
printf '#include <stdint.h>\nint64_t pk_val(void) { return 1; }\n' > "$sf_dir/pk/native/src/pk_shim.c"
printf 'extern "C" { fn pk_val(): i64; }\nfn val(): int { return pk_val() as int; }\n' > "$sf_dir/pk/pk.vt"
printf 'import { val } from "pk/pk";\nfn main() { print("val=" + str(val())); }\n' > "$sf_dir/main.vt"
cp -p "$sf_dir/pk/native/src/pk_shim.c" "$sf_dir/orig.c"
touch -d '2 hours ago' "$sf_dir/orig.c" "$sf_dir/pk/native/src/pk_shim.c"
sf1=$(VYTO_OBJ_CACHE=off ./vytoc run "$sf_dir/main.vt" --modpath "$sf_dir" 2>&1)
sed 's/return 1;/return 2;/' "$sf_dir/orig.c" > "$sf_dir/pk/native/src/pk_shim.c"
sf2=$(VYTO_OBJ_CACHE=off ./vytoc run "$sf_dir/main.vt" --modpath "$sf_dir" 2>&1)
cp -p "$sf_dir/orig.c" "$sf_dir/pk/native/src/pk_shim.c"
sf3=$(VYTO_OBJ_CACHE=off ./vytoc run "$sf_dir/main.vt" --modpath "$sf_dir" 2>&1)
if [ "$sf1" = "val=1" ] && [ "$sf2" = "val=2" ] && [ "$sf3" = "val=1" ]; then
    echo "PASS shim_restore_fallback"
else
    echo "FAIL shim_restore_fallback (original: $sf1, injected: $sf2, restored with old mtime: $sf3)"
    fail=1
fi
rm -rf "$sf_dir"

# --- two builds of ONE entry at once: both must run the right program ---
#
# Two terminals, or a test pool, building the same file share its .vyto-cache.
# The generated .c/.h were rewritten in place and the exe linked straight to its
# path, so one build compiled a file the other had truncated, or exec'd an exe
# that was half written ("cannot exec .../main"): 67 of 80 runs failed this way
# before both went through a temporary and rename(). Each round starts from a
# fresh entry dir, so all eight emit, link and run together.
cb_dir=tests/tmp/concurrent_build; cb_bad=0
for cb_round in 1 2 3; do
    rm -rf "$cb_dir"; mkdir -p "$cb_dir"
    printf 'import { Vec2 } from "vyto/geom";\nfn main() { print("len=" + str(Vec2(3.0, 4.0).len())); }\n' \
        > "$cb_dir/main.vt"
    for cb_i in 1 2 3 4 5 6 7 8; do
        ( ./vytoc run "$cb_dir/main.vt" > "$cb_dir/out$cb_i" 2>&1; echo "rc=$?" >> "$cb_dir/out$cb_i" ) &
    done
    wait
    for cb_i in 1 2 3 4 5 6 7 8; do
        if [ "$(cat "$cb_dir/out$cb_i")" != "$(printf 'len=5\nrc=0')" ]; then
            cb_bad=$((cb_bad + 1)); cb_last=$(head -1 "$cb_dir/out$cb_i")
        fi
    done
done
if [ "$cb_bad" -eq 0 ] && ! ls -a "$cb_dir/.vyto-cache/main" | grep -q 'tmp'; then
    echo "PASS concurrent_builds_one_entry"
else
    echo "FAIL concurrent_builds_one_entry ($cb_bad of 24 runs wrong, e.g.: ${cb_last:-a temporary was left behind})"
    fail=1
fi
rm -rf "$cb_dir"

# --- a build may not store ANOTHER build's object under its own key ---
#
# Two builds of one entry share its .vyto-cache/<entry>/mod_*.c, and a debug
# and a --release build emit different C there (checked vs plain arithmetic).
# Compiling from that file, the debug build's cc read the text the release build
# had just written and its object went into the SHARED cache under the debug
# key: every later debug build of the program, however sequential, linked it
# and lost its overflow checks (it hit UBSan on the C instead of the Vyto
# panic). Now a build compiles from a private copy of the text it keyed.
# A handshake, not a sleep, makes the overlap certain: the first cc to compile
# mod_main.c (the debug build's) holds until the second one starts, and the
# release build is started only once the first is holding. By the time the
# release build's cc runs, that build has written its C into the shared dir.
pz_dir=$(pwd)/tests/tmp/key_poison
rm -rf "$pz_dir"; mkdir -p "$pz_dir/obj"
cat > "$pz_dir/slowcc" <<PZCC
#!/bin/sh
case "\$*" in *mod_main.c*)
    if mkdir "$pz_dir/first" 2>/dev/null; then
        i=0; while [ ! -e "$pz_dir/go" ] && [ \$i -lt 400 ]; do sleep 0.05; i=\$((i + 1)); done
    else
        : > "$pz_dir/go"
    fi ;;
esac
exec cc "\$@"
PZCC
chmod +x "$pz_dir/slowcc"
printf 'fn main() {\n    let x = 4611686018427387904 * (args().len + 2);\n    print(str(x));\n}\n' \
    > "$pz_dir/main.vt"
VYTO_OBJ_CACHE="$pz_dir/obj" ./vytoc run "$pz_dir/main.vt" --cc "$pz_dir/slowcc" > "$pz_dir/d1" 2>&1 &
pz_pid=$!
i=0; while [ ! -d "$pz_dir/first" ] && [ $i -lt 400 ]; do sleep 0.05; i=$((i + 1)); done
VYTO_OBJ_CACHE="$pz_dir/obj" ./vytoc run "$pz_dir/main.vt" --cc "$pz_dir/slowcc" --release > "$pz_dir/r1" 2>&1
wait "$pz_pid"
rm -rf "$pz_dir/.vyto-cache"     # re-emit, so the next build asks the shared cache
pz_dbg=$(VYTO_OBJ_CACHE="$pz_dir/obj" ./vytoc run "$pz_dir/main.vt" --cc "$pz_dir/slowcc" 2>&1)
pz_rel=$(VYTO_OBJ_CACHE="$pz_dir/obj" ./vytoc run "$pz_dir/main.vt" --cc "$pz_dir/slowcc" --release 2>&1)
case "$pz_dbg" in
    *"panic: integer overflow"*)
        if [ "$pz_rel" = "-9223372036854775808" ]; then echo "PASS object_key_not_poisoned"
        else echo "FAIL object_key_not_poisoned (release build: $pz_rel)"; fail=1; fi ;;
    *) echo "FAIL object_key_not_poisoned (a later debug build linked another build's object: $(printf '%s' "$pz_dbg" | head -1))"
       fail=1 ;;
esac
rm -rf "$pz_dir"

# --- an empty cached object is a miss, not a link failure ---
#
# Nothing is fsync'd before an object is renamed into the cache, so a hard
# reboot can leave an object empty under its real key (seen 2026-12-28: every
# build of that entry then failed with "undefined reference to `main'" until
# the file was deleted by hand). Every object of a build is emptied, as a
# crash would leave them; the next build must compile them again and run.
# Fault-injected (obj_usable back to file_exists: "link failed") to confirm it fails.
eo_dir=tests/tmp/emptyobj
rm -rf "$eo_dir"; mkdir -p "$eo_dir"
printf 'export fn twice(x: int): int { return x * 2; }\n' > "$eo_dir/helper.vt"
printf 'import { twice } from "helper";\nfn main() { print("twice=" + str(twice(21))); }\n' > "$eo_dir/main.vt"
# Each build links a new exe: `vytoc run` with nothing changed reuses the one
# it linked and never reads the objects (a first version of this test passed
# against the unfixed compiler that way).
VYTO_OBJ_CACHE="$eo_dir/obj" ./vytoc build "$eo_dir/main.vt" -o "$eo_dir/a1" > /dev/null 2>&1
eo1=$("$eo_dir/a1" 2>&1)
eo_n=$(find "$eo_dir/obj" -name '*.o' | wc -l)
find "$eo_dir/obj" -name '*.o' -exec sh -c ': > "$1"' _ {} \;
eo_log=$(VYTO_OBJ_CACHE="$eo_dir/obj" ./vytoc build "$eo_dir/main.vt" -o "$eo_dir/a2" 2>&1)
eo2=$("$eo_dir/a2" 2>&1)
eo_empty=$(find "$eo_dir/obj" -name '*.o' -size 0 | wc -l)
if [ "$eo1" = "twice=42" ] && [ "$eo2" = "twice=42" ] && [ "$eo_n" -ge 2 ] && [ "$eo_empty" -eq 0 ]; then
    echo "PASS empty_object_recompiled"
else
    echo "FAIL empty_object_recompiled (first: $eo1; after emptying $eo_n objects: $(printf '%s' "$eo_log" | tail -1); still empty: $eo_empty)"
    fail=1
fi
rm -rf "$eo_dir"

exit $fail
