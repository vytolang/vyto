#!/bin/sh
# the freestanding runtime profile and every package's VT_NO_LIBC arm
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/freestanding.sh
. "$(dirname "$0")/_prelude.sh"

# --- freestanding runtime profile: -DVT_NO_LIBC path builds, links, runs ---
# The runtime is compiled with no libc and reaches the host only through the six
# vt_host_* hooks; host_hooks.c bridges them to libc as a no-cross-toolchain
# stand-in. Also asserts the runtime object references zero libc symbols.
./vytoc build examples/01_hello.vt --freestanding --cc gcc \
        -o examples/.vyto-cache/libhello_fs.a >/dev/null 2>&1 &&
    cc -c examples/freestanding/host_hooks.c -o examples/.vyto-cache/host_hooks.o 2>/dev/null &&
    cc examples/.vyto-cache/host_hooks.o examples/.vyto-cache/libhello_fs.a \
       -o examples/.vyto-cache/hello_fs 2>/dev/null
if [ "$(examples/.vyto-cache/hello_fs 2>/dev/null | head -1)" = "hello, vyto" ] &&
   [ "$(examples/.vyto-cache/hello_fs 2>/dev/null | sed -n 5p)" = "x*2 = 5" ]; then
    echo "PASS freestanding_build_run"
else
    echo "FAIL freestanding_build_run"
    fail=1
fi
# Every symbol the freestanding archive leaves undefined must be a vt_host_*
# hook. Read from the archive itself: the runtime object's name in the cache is
# a content hash, and this check once read a fixed path that no longer existed,
# so nm failed silently and it passed while checking nothing. An archive that
# defines nothing (not built, unreadable) is a failure, not a pass.
fs_nm=$(nm examples/.vyto-cache/libhello_fs.a 2>/dev/null)
fs_defined=$(printf '%s\n' "$fs_nm" | awk 'NF == 3 && $2 ~ /^[TDBRCV]$/ {print $3}' | sort -u)
fs_libc=$(printf '%s\n' "$fs_nm" | awk '$1 == "U" {print $2}' | sort -u |
          grep -vx -F "$(printf '%s\n' "$fs_defined")" | grep -v '^vt_host_')
if [ -z "$fs_defined" ]; then
    echo "FAIL freestanding_no_libc (could not read the freestanding archive)"
    fail=1
elif [ -n "$fs_libc" ]; then
    echo "FAIL freestanding_no_libc (the runtime references a libc symbol)"
    printf '%s\n' "$fs_libc" | head
    fail=1
else
    echo "PASS freestanding_no_libc"
fi
if ./vytoc run examples/01_hello.vt --freestanding 2>&1 | grep -q "not a runnable executable"; then
    echo "PASS freestanding_run_refused"
else
    echo "FAIL freestanding_run_refused"
    fail=1
fi
# A package shim under --freestanding. 01_hello imports nothing, so it never
# exercises a native/src at all; vyto/mmap is the first shim in the tree with a
# VT_NO_LIBC arm, and without this nothing would notice if that arm rotted.
if ./vytoc build tests/fixtures/mmap_freestanding.vt --freestanding --cc gcc \
        -o examples/.vyto-cache/libmmap_fs.a >/dev/null 2>&1; then
    echo "PASS freestanding_shim_stub"
else
    echo "FAIL freestanding_shim_stub (vyto/mmap's VT_NO_LIBC arm does not build)"
    fail=1
fi
# Same shape for vyto/crypto/openssl, and it needs its own fixture for the same
# reason: nothing else in the suite compiles that shim without a libc, so its
# stub arm is the kind of thing that rots without anyone noticing until a
# freestanding build of an unrelated program stops linking.
if ./vytoc build tests/fixtures/openssl_freestanding.vt --freestanding --cc gcc \
        -o examples/.vyto-cache/libossl_fs.a >/dev/null 2>&1; then
    echo "PASS freestanding_openssl_stub"
else
    echo "FAIL freestanding_openssl_stub (vyto/crypto/openssl's VT_NO_LIBC arm does not build)"
    fail=1
fi
# vyto/net/uring's shim makes raw syscalls and maps the rings. Read with nm,
# not the exit status (ar resolves nothing): the stub arm defines every vtu_*
# entry point and reaches no syscall, mmap or rlimit call.
if ./vytoc build tests/fixtures/uring_freestanding.vt --freestanding --cc gcc \
        -o examples/.vyto-cache/liburing_fs.a >/dev/null 2>&1 &&
   nm examples/.vyto-cache/liburing_fs.a 2>/dev/null | grep -q ' T vtu_open$' &&
   ! nm examples/.vyto-cache/liburing_fs.a 2>/dev/null | grep -qE ' U (syscall|mmap|munmap|getrlimit|setrlimit)$'; then
    echo "PASS freestanding_uring_stub"
else
    echo "FAIL freestanding_uring_stub (vyto/net/uring's VT_NO_LIBC arm does not build, or reaches libc)"
    fail=1
fi
# vyto/net/websocket's shim takes its mask bytes from getrandom, /dev/urandom
# or rand(). Read with nm: the stub arm defines ws_random and the two codec
# loops, and reaches none of those.
if ./vytoc build tests/fixtures/websocket_freestanding.vt --freestanding --cc gcc \
        -o examples/.vyto-cache/libws_fs.a >/dev/null 2>&1 &&
   nm examples/.vyto-cache/libws_fs.a 2>/dev/null | grep -q ' T ws_random$' &&
   nm examples/.vyto-cache/libws_fs.a 2>/dev/null | grep -q ' T ws_xor_mask$' &&
   ! nm examples/.vyto-cache/libws_fs.a 2>/dev/null | grep -qE ' U (getrandom|fopen|fread|rand|srand|time|BCryptGenRandom)$'; then
    echo "PASS freestanding_websocket_stub"
else
    echo "FAIL freestanding_websocket_stub (vyto/net/websocket's VT_NO_LIBC arm does not build, or reaches libc)"
    fail=1
fi
# A freestanding archive holds the objects of the build that made it. It was
# rebuilt only when Vyto code compiled, so a shim edit never reached it: B's
# build kept A's object, and so did A's again (a cache hit). Every step is
# checked, both ways: a check of the last step alone passes on the stuck
# archive. Read with nm.
fa="$CASE_TMP/fsarc"
mkdir -p "$fa/native/src"
printf 'extern "C" { fn fsarc_v(): i32; }\nexport fn fsarc(): int { return fsarc_v() as int; }\n' > "$fa/fsarcmod.vt"
printf 'import { fsarc } from "fsarcmod";\nfn main() { print(str(fsarc())); }\n' > "$fa/app.vt"
fsarc_build() {   # MARK: write the shim with that marker symbol, archive, list its symbols
    printf 'int fsarc_mark_%s;\nint fsarc_v(void) { return 1; }\n' "$1" > "$fa/native/src/fsarc.c"
    ./vytoc build "$fa/app.vt" --freestanding --cc gcc -o "$fa/libapp.a" >/dev/null 2>&1 &&
        nm "$fa/libapp.a" 2>/dev/null
}
fsarc_ok=true
for m in a b a; do
    syms=$(fsarc_build $m)
    other=a; [ $m = a ] && other=b
    if ! echo "$syms" | grep -q "fsarc_mark_$m\$" || echo "$syms" | grep -q "fsarc_mark_$other\$"; then
        fsarc_ok=false
    fi
done
if $fsarc_ok; then
    echo "PASS freestanding_archive_follows_objects"
else
    echo "FAIL freestanding_archive_follows_objects (the archive kept an object from the previous build)"
    fail=1
fi
# And for vyto/desktop/secret, whose shim reaches open/fopen/rename and, on
# Windows, crypt32. Read with nm, not the exit status (ar resolves nothing, so
# a bypassed guard would still "build"): the stub arm defines every vsec_*
# entry point and needs no file call at all.
if ./vytoc build tests/fixtures/secret_freestanding.vt --freestanding --cc gcc \
        -o examples/.vyto-cache/libsecret_fs.a >/dev/null 2>&1 &&
   nm examples/.vyto-cache/libsecret_fs.a 2>/dev/null | grep -q ' T vsec_save$' &&
   ! nm examples/.vyto-cache/libsecret_fs.a 2>/dev/null | grep -qE ' U (open|fopen|rename|unlink|fchmod)$'; then
    echo "PASS freestanding_secret_stub"
else
    echo "FAIL freestanding_secret_stub (vyto/desktop/secret's VT_NO_LIBC arm does not build, or reaches libc)"
    fail=1
fi
# And for vyto/media/image, whose shim instantiates stb_image_write — a header
# that needs malloc, stdio and sprintf, so an unguarded include would break the
# freestanding build of anything importing the package. The fixture imports only
# the encoder, never vyto/media/image/decode, which reaches blend2d (C++) and
# could never build here; that module split is what makes this test possible.
#
# The archive is read with nm rather than trusting the exit status (ar resolves
# nothing, so a bypassed guard would still "build"): the object defining the
# decoder entry point (stb_image joined stb_image_write in 2026-11) must
# reference no external symbol at all.
if ./vytoc build tests/fixtures/image_freestanding.vt --freestanding --cc gcc \
        -o examples/.vyto-cache/libimg_fs.a >/dev/null 2>&1; then
    img_obj=$(nm -A examples/.vyto-cache/libimg_fs.a 2>/dev/null \
        | awk '/ T vimg_decode_into$/ { split($1, a, ":"); print a[2]; exit }')
    img_undef=$(nm -A examples/.vyto-cache/libimg_fs.a 2>/dev/null \
        | grep -c ":$img_obj: *U ")
    if [ -n "$img_obj" ] && [ "$img_undef" -eq 0 ]; then
        echo "PASS freestanding_image_stub"
    else
        echo "FAIL freestanding_image_stub (stub object '$img_obj' has $img_undef undefined symbols)"
        fail=1
    fi
else
    echo "FAIL freestanding_image_stub (vyto/media/image's VT_NO_LIBC arm does not build)"
    fail=1
fi
# vyto/net/ifaces: getifaddrs on POSIX, GetAdaptersAddresses on Win32. Read with
# nm, not the exit status (ar resolves nothing): the object defining vif_list
# must reference no external symbol, which a bypassed guard would.
if ./vytoc build tests/fixtures/ifaces_freestanding.vt --freestanding --cc gcc \
        -o examples/.vyto-cache/libvif_fs.a >/dev/null 2>&1; then
    vif_obj=$(nm -A examples/.vyto-cache/libvif_fs.a 2>/dev/null \
        | awk '/ T vif_list$/ { split($1, a, ":"); print a[2]; exit }')
    vif_undef=$(nm -A examples/.vyto-cache/libvif_fs.a 2>/dev/null \
        | grep -c ":$vif_obj: *U ")
    if [ -n "$vif_obj" ] && [ "$vif_undef" -eq 0 ]; then
        echo "PASS freestanding_ifaces_stub"
    else
        echo "FAIL freestanding_ifaces_stub (stub object '$vif_obj' has $vif_undef undefined symbols)"
        fail=1
    fi
else
    echo "FAIL freestanding_ifaces_stub (vyto/net/ifaces's VT_NO_LIBC arm does not build)"
    fail=1
fi
# vyto/media/audio: miniaudio needs pthreads, dlopen and libm, so both shim
# TUs carry a VT_NO_LIBC arm (audio_ma.c becomes empty). Read with nm, not the
# exit status: the object defining vaud_open must reference nothing, and no
# object in the archive may reference pthread_create — which is what a
# bypassed guard around the miniaudio implementation would leave behind.
if ./vytoc build tests/fixtures/audio_freestanding.vt --freestanding --cc gcc \
        -o examples/.vyto-cache/libaud_fs.a >/dev/null 2>&1; then
    aud_obj=$(nm -A examples/.vyto-cache/libaud_fs.a 2>/dev/null \
        | awk '/ T vaud_open$/ { split($1, a, ":"); print a[2]; exit }')
    aud_undef=$(nm -A examples/.vyto-cache/libaud_fs.a 2>/dev/null \
        | grep -c ":$aud_obj: *U ")
    aud_thr=$(nm -A examples/.vyto-cache/libaud_fs.a 2>/dev/null | grep -c " U pthread_create")
    # cue_shim.c is in the same native/src, so it is compiled too: its stub
    # object must be as clean
    cue_obj=$(nm -A examples/.vyto-cache/libaud_fs.a 2>/dev/null \
        | awk '/ T vcue_play$/ { split($1, a, ":"); print a[2]; exit }')
    cue_undef=$(nm -A examples/.vyto-cache/libaud_fs.a 2>/dev/null \
        | grep -c ":$cue_obj: *U ")
    [ -n "$cue_obj" ] || cue_undef=1
    aud_undef=$((aud_undef + cue_undef))
    if [ -n "$aud_obj" ] && [ "$aud_undef" -eq 0 ] && [ "$aud_thr" -eq 0 ]; then
        echo "PASS freestanding_audio_stub"
    else
        echo "FAIL freestanding_audio_stub (stub '$aud_obj' has $aud_undef undefined, $aud_thr pthread refs)"
        fail=1
    fi
else
    echo "FAIL freestanding_audio_stub (vyto/media/audio's VT_NO_LIBC arm does not build)"
    fail=1
fi
# vyto/desktop/notify: its Linux arm dlopens libdbus and starts a pthread, so
# the stub arm must answer alone. Same nm reading: the object defining
# vnot_show references nothing.
if ./vytoc build tests/fixtures/notify_freestanding.vt --freestanding --cc gcc \
        -o examples/.vyto-cache/libnot_fs.a >/dev/null 2>&1; then
    not_obj=$(nm -A examples/.vyto-cache/libnot_fs.a 2>/dev/null \
        | awk '/ T vnot_show$/ { split($1, a, ":"); print a[2]; exit }')
    not_undef=$(nm -A examples/.vyto-cache/libnot_fs.a 2>/dev/null \
        | grep -c ":$not_obj: *U ")
    if [ -n "$not_obj" ] && [ "$not_undef" -eq 0 ]; then
        echo "PASS freestanding_notify_stub"
    else
        echo "FAIL freestanding_notify_stub (stub '$not_obj' has $not_undef undefined symbols)"
        fail=1
    fi
else
    echo "FAIL freestanding_notify_stub (vyto/desktop/notify's VT_NO_LIBC arm does not build)"
    fail=1
fi
if ./vytoc build tests/fixtures/d2d_stub.vt --freestanding --cc gcc \
        -o examples/.vyto-cache/libd2d_fs.a >/dev/null 2>&1; then
    d2d_obj=$(nm -A examples/.vyto-cache/libd2d_fs.a 2>/dev/null \
        | awk '/ T d2d_ok$/ { split($1, a, ":"); print a[2]; exit }')
    d2d_undef=$(nm -A examples/.vyto-cache/libd2d_fs.a 2>/dev/null \
        | grep -c ":$d2d_obj: *U ")
    if [ -n "$d2d_obj" ] && [ "$d2d_undef" -eq 0 ]; then
        echo "PASS freestanding_d2d_stub"
    else
        echo "FAIL freestanding_d2d_stub (shim object '$d2d_obj' has $d2d_undef undefined symbols)"
        fail=1
    fi
else
    echo "FAIL freestanding_d2d_stub (vyto/win/d2d's stub arm does not build freestanding)"
    fail=1
fi
# native/<triple>/src and native/<triple>/stage (src/main.c). Each triple dir
# of the fixture defines its own pt_target(), so the string that links says
# which dir compiled; a Linux build must contain none of the Windows source and
# must not receive the Windows-only staged file. The edit check copies the
# fixture so a per-triple source change is proven to reach the object (it keys
# on its own tree, not native/src's).
got=$(./vytoc run tests/fixtures/pertriple_main.vt 2>&1)
if [ "$got" = "common + linux-x64 src" ]; then
    echo "PASS pertriple_host"
else
    echo "FAIL pertriple_host (got: $got)"
    fail=1
fi
ptd=tests/tmp/pertriple; rm -rf "$ptd"; mkdir -p "$ptd/bin"
if ./vytoc build tests/fixtures/pertriple_main.vt -o "$ptd/bin/pt" >/dev/null 2>&1 \
        && ! grep -aq PT_WIN_MARKER "$ptd/bin/pt" && [ ! -e "$ptd/bin/pt_staged.txt" ]; then
    echo "PASS pertriple_host_excludes_windows"
else
    echo "FAIL pertriple_host_excludes_windows (Windows-only source or staged file reached a Linux build)"
    fail=1
fi
if command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1; then
    r=bad
    if ./vytoc build tests/fixtures/pertriple_main.vt --target windows-x64 \
            -o "$ptd/bin/pt.exe" >/dev/null 2>&1 \
            && grep -aq PT_WIN_MARKER "$ptd/bin/pt.exe" \
            && ! grep -aq "linux-x64 src" "$ptd/bin/pt.exe" \
            && [ -f "$ptd/bin/pt_staged.txt" ]; then
        r=ok
    fi
    [ $r = ok ] && echo "PASS pertriple_windows" || { echo "FAIL pertriple_windows"; fail=1; }
    cp -r tests/fixtures/pertriple tests/fixtures/pertriple_main.vt "$ptd/"
    sed -i 's/PT_WIN_MARKER/PT_WIN_EDITED/' "$ptd/pertriple/native/windows-x64/src/pt_target.c"
    if ./vytoc build "$ptd/pertriple_main.vt" --target windows-x64 \
            -o "$ptd/bin/pt2.exe" >/dev/null 2>&1 \
            && grep -aq PT_WIN_EDITED "$ptd/bin/pt2.exe"; then
        echo "PASS pertriple_edit_recompiles"
    else
        echo "FAIL pertriple_edit_recompiles (an edit under native/windows-x64/src served a stale object)"
        fail=1
    fi
else
    echo "SKIP pertriple_windows (no mingw-w64)"
fi
# file_mkdirs with backslashes: one folder name on POSIX (its Windows golden,
# nested folders, runs in the staged Windows suite). Before the fix Windows
# made nothing at all, since only '/' split components — every app that made
# a folder under dataDir()/configDir() silently failed to save there.
rm -rf tests/tmp/mkbs*
got=$(./vytoc run tests/fixtures/mkdirs_backslash.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/mkdirs_backslash.expected)" ]; then
    echo "PASS mkdirs_backslash"
else
    echo "FAIL mkdirs_backslash (got: $got)"
    fail=1
fi

exit $fail
