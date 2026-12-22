#!/bin/sh
# Windows exe groundwork, cross-built
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/windows.sh
. "$(dirname "$0")/_prelude.sh"

# --- Windows exe groundwork: PE headers, resources, the --manifest program --
# Cross-built here and read back with mingw objdump, so every property of a
# Windows exe that does not need Windows to observe is checked on every run:
# subsystem, ASLR/DEP, the embedded manifest, icon and version info, strip,
# relink on a link-only change, DLL naming and export. Needs mingw; SKIPs
# without it.
if command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1 &&
   command -v x86_64-w64-mingw32-objdump >/dev/null 2>&1 &&
   command -v x86_64-w64-mingw32-windres >/dev/null 2>&1; then
    wd=tests/tmp/winpe
    rm -rf "$wd"; mkdir -p "$wd"
    OD=x86_64-w64-mingw32-objdump
    W="--target windows-x64"
    GM="--manifest tests/fixtures/win_gui_manifest.vt"
    win_check() {
        if [ "$2" = ok ]; then echo "PASS $1"; else echo "FAIL $1 ($2)"; fail=1; fi
    }
    pe_subsys() { $OD -p "$1" 2>/dev/null | awk '/^Subsystem/{print $2}'; }
    # top-level resource type IDs: 3 ICON, e GROUP_ICON, 10 VERSION, 18 MANIFEST
    pe_rtypes() {
        $OD -p "$1" 2>/dev/null | awk '/^0[0-9a-f][0-9a-f]   Entry: ID: /{print $4}' |
            tr -d ',' | tr '\n' ' '
    }
    gui=$wd/gui.exe; con=$wd/con.exe
    # shellcheck disable=SC2086
    ./vytoc build tests/fixtures/win_gui_app.vt $W $GM -o "$gui" >/dev/null 2>&1
    # shellcheck disable=SC2086
    ./vytoc build tests/fixtures/win_console_app.vt $W -o "$con" >/dev/null 2>&1

    r=$(pe_subsys "$gui"); [ "$r" = 00000002 ] && r=ok
    win_check win_pe_gui_subsystem "$r"
    r=$(pe_subsys "$con"); [ "$r" = 00000003 ] && r=ok
    win_check win_pe_console_subsystem "$r"
    dc=$($OD -p "$con" 2>/dev/null | awk '/^DllCharacteristics/{print $2}')
    # 0x40 DYNAMIC_BASE (ASLR) | 0x100 NX_COMPAT (DEP)
    r="DllCharacteristics=$dc"; [ -n "$dc" ] && [ $((0x$dc & 0x140)) -eq 320 ] && r=ok
    win_check win_pe_aslr_dep "$r"
    r=$(pe_rtypes "$gui")
    case "$r" in *0x000003*0x00000e*0x000010*0x000018*) r=ok ;; esac
    win_check win_pe_gui_resources "$r"
    r=$(pe_rtypes "$con"); [ "$r" = "0x000018 " ] && r=ok
    win_check win_pe_console_manifest_only "$r"
    r=missing
    grep -aq dpiAware "$gui" && grep -aq asInvoker "$gui" && grep -aq activeCodePage "$con" && r=ok
    win_check win_pe_manifest_content "$r"
    vi=$(strings -el "$gui")
    r=missing
    echo "$vi" | grep -qx "Vyto Test App" && echo "$vi" | grep -qx "1.2.3" &&
        echo "$vi" | grep -qxF '(c) 2026 Vyto "tests"' && r=ok
    win_check win_pe_version_info "$r"

    # --console flips the subsystem and back with no --clean: the link stamp
    # must relink on a link-only change, both ways.
    # shellcheck disable=SC2086
    ./vytoc build tests/fixtures/win_gui_app.vt $W $GM --console -o "$gui" >/dev/null 2>&1
    a=$(pe_subsys "$gui")
    # shellcheck disable=SC2086
    ./vytoc build tests/fixtures/win_gui_app.vt $W $GM -o "$gui" >/dev/null 2>&1
    b=$(pe_subsys "$gui")
    r="$a then $b"; [ "$a" = 00000003 ] && [ "$b" = 00000002 ] && r=ok
    win_check win_pe_relink_on_flag "$r"

    # --release strips: the debug build has debug sections, the release none.
    rel=$wd/rel.exe
    # shellcheck disable=SC2086
    ./vytoc build tests/fixtures/win_console_app.vt $W --release -o "$rel" >/dev/null 2>&1
    nd=$($OD -h "$con" 2>/dev/null | grep -c '\.debug')
    nr=$($OD -h "$rel" 2>/dev/null | grep -c '\.debug')
    r="debug sections: debug build $nd, release $nr"; [ "$nd" -gt 0 ] && [ "$nr" -eq 0 ] && r=ok
    win_check win_pe_release_strip "$r"

    # --shared names a .dll and exports exactly the loader entry.
    # shellcheck disable=SC2086
    dll=$(./vytoc build tests/fixtures/win_console_app.vt $W --shared 2>/dev/null | tail -1)
    ex=$($OD -p "$dll" 2>/dev/null | sed -n '/\[Ordinal\/Name Pointer\] Table/,/^$/p' |
         grep -c 'vyto_app_main')
    r="$dll exports vyto_app_main: $ex"
    case "$dll" in *.dll) [ "$ex" = 1 ] && r=ok ;; esac
    win_check win_pe_shared_dll "$r"

    # .dpi("unaware") drops dpiAware; no --manifest still embeds the manifest,
    # and per-monitor is its default: "true/pm" (what Windows 7 and 8 read, as
    # system aware) plus dpiAwareness for 10. .dpi("system") is plain "true".
    un=$wd/unaware.exe; plain=$wd/plain.exe; sys=$wd/sysdpi.exe
    # shellcheck disable=SC2086
    ./vytoc build tests/fixtures/win_gui_app.vt $W \
        --manifest tests/fixtures/win_unaware_manifest.vt -o "$un" >/dev/null 2>&1
    # shellcheck disable=SC2086
    ./vytoc build tests/fixtures/win_gui_app.vt $W -o "$plain" >/dev/null 2>&1
    # shellcheck disable=SC2086
    ./vytoc build tests/fixtures/win_gui_app.vt $W \
        --manifest tests/fixtures/win_system_dpi_manifest.vt -o "$sys" >/dev/null 2>&1
    r=bad
    ! grep -aq dpiAware "$un" && grep -aq asInvoker "$un" &&
        grep -aq '>true/pm</dpiAware>' "$plain" &&
        grep -aq '>PerMonitorV2, PerMonitor</dpiAwareness>' "$plain" &&
        grep -aq '>true</dpiAware>' "$sys" && ! grep -aq dpiAwareness "$sys" &&
        [ "$(pe_rtypes "$plain")" = "0x000018 " ] && r=ok
    win_check win_pe_dpi_and_default_manifest "$r"

    # A manifest program that refuses fails the build, naming the problem.
    # shellcheck disable=SC2086
    out=$(./vytoc build tests/fixtures/win_gui_app.vt $W \
          --manifest tests/fixtures/win_bad_manifest.vt -o "$wd/bad.exe" 2>&1)
    st=$?
    r="status $st"
    [ "$st" -ne 0 ] && echo "$out" | grep -q 'version "1.x"' && r=ok
    win_check win_manifest_refusal_fails_build "$r"

    # --- the Windows 7 import audit (src/peaudit.c) ---
    # A clean exe passes; an exe importing a Windows 8 function and a DLL
    # built against the Universal CRT must each fail with their own reason.
    # The two failures are the audit's fault injection: an audit stubbed out to
    # PASS everything fails both, and one that only checks the exit status
    # would not tell the two rules apart.
    # shellcheck disable=SC2086
    out=$(./vytoc build tests/fixtures/win_console_app.vt $W --audit -o "$wd/aud.exe" 2>&1)
    st=$?
    r="status $st: $out"
    [ "$st" -eq 0 ] && echo "$out" | grep -q "^PASS pe_audit aud.exe" && r=ok
    win_check win_audit_pass "$r"
    # shellcheck disable=SC2086
    out=$(./vytoc build tests/fixtures/win_win8_import.vt $W --audit -o "$wd/w8.exe" 2>&1)
    st=$?
    r="status $st"
    [ "$st" -ne 0 ] &&
        echo "$out" | grep -q "kernel32.dll!GetSystemTimePreciseAsFileTime does not exist on Windows 7" &&
        r=ok
    win_check win_audit_win8_fails "$r"
    r="no ucrt dll"
    if x86_64-w64-mingw32-gcc -shared -nostdlib -o "$wd/ucrt.dll" tests/fixtures/win_ucrt.c \
            -lucrt -lkernel32 >/dev/null 2>&1; then
        out=$(./vytoc audit "$wd/ucrt.dll" 2>&1)
        st=$?
        r="status $st"
        [ "$st" -ne 0 ] && echo "$out" | grep -q "imports the Universal CRT (api-ms-win-crt-" && r=ok
    fi
    win_check win_audit_ucrt_fails "$r"

    # --- vyto/net on Windows: curl + mbedTLS from vendored source ---
    # No curl DLL beside the exe any more, the CA bundle staged instead, and
    # an import table that passes the Windows 7 audit; then the same with
    # --bundle, which the DLL never allowed.
    nd=$wd/net; mkdir -p "$nd/b"
    # shellcheck disable=SC2086
    ./vytoc build examples/47_http.vt $W -o "$nd/h.exe" >/dev/null 2>&1
    r=bad
    [ -f "$nd/h.exe" ] && [ -f "$nd/cacert.pem" ] && ! ls "$nd"/*.dll >/dev/null 2>&1 &&
        ./vytoc audit "$nd/h.exe" >/dev/null 2>&1 && r=ok
    win_check win_net_static "$r"
    # shellcheck disable=SC2086
    ./vytoc build examples/47_http.vt $W --bundle -o "$nd/b/h.exe" >/dev/null 2>&1
    r=bad
    [ -f "$nd/b/h.exe" ] && [ -f "$nd/b/cacert.pem" ] && ./vytoc audit "$nd/b/h.exe" >/dev/null 2>&1 &&
        r=ok
    win_check win_net_bundle "$r"

    # --- --installer: a per-machine setup asks for administrator rights and
    # carries the payload as RCDATA (type 0x0a), a per-user one does not ask;
    # both, and the uninstaller inside, pass the Windows 7 audit. A service
    # with --per-user is refused: a service needs a per-machine install.
    idir=$wd/inst; mkdir -p "$idir/m" "$idir/u"
    # shellcheck disable=SC2086
    ./vytoc build tests/fixtures/win_console_app.vt $W $GM --installer -o "$idir/m/app.exe" >/dev/null 2>&1
    ms=$(ls "$idir"/m/*-setup.exe 2>/dev/null | head -1)
    r="no setup.exe"
    if [ -n "$ms" ]; then
        r="resources: $(pe_rtypes "$ms")"
        grep -aq requireAdministrator "$ms" && pe_rtypes "$ms" | grep -q "0x00000a" &&
            ./vytoc audit "$ms" >/dev/null 2>&1 && r=ok
    fi
    win_check win_installer_machine "$r"
    # shellcheck disable=SC2086
    ./vytoc build tests/fixtures/win_console_app.vt $W $GM --installer --per-user -o "$idir/u/app.exe" >/dev/null 2>&1
    us=$(ls "$idir"/u/*-setup.exe 2>/dev/null | head -1)
    r="no per-user setup.exe"
    if [ -n "$us" ]; then
        r="manifest level wrong"
        ! grep -aq requireAdministrator "$us" && grep -aq asInvoker "$us" && r=ok
    fi
    win_check win_installer_per_user "$r"
    # shellcheck disable=SC2086
    out=$(./vytoc build tests/win/service_demo.vt $W --manifest tests/win/service_demo_manifest.vt \
          --installer --per-user -o "$idir/u/svc.exe" 2>&1)
    r="status ok: $out"
    echo "$out" | grep -q "needs a per-machine" && r=ok
    win_check win_installer_service_needs_machine "$r"

    # A suite: the till plus two services, one installer. --verbose lists the
    # payload; every program and the uninstaller must be in it, once.
    sdir=$wd/suite; mkdir -p "$sdir"
    # shellcheck disable=SC2086
    out=$(./vytoc build apps/pos_suite/pos_win.vt $W --release --installer --verbose \
          --manifest apps/pos_suite/pos_manifest.vt -o "$sdir/pos.exe" 2>&1)
    names=$(echo "$out" | sed -n 's/^installer payload: //p' | sort | tr '\n' ' ')
    ss=$(ls "$sdir"/*-setup.exe 2>/dev/null | head -1)
    r="payload: $names"
    [ "$names" = "payments.exe pos.exe stock.exe " ] && [ -n "$ss" ] && ./vytoc audit "$ss" >/dev/null 2>&1 && r=ok
    win_check win_installer_suite "$r"

    # --- --sign: Authenticode via osslsigncode, with a throwaway self-signed
    # certificate made here. The signature must be real (a non-empty
    # certificate table that osslsigncode verifies against that certificate),
    # must not disturb the import audit, and the password must reach
    # osslsigncode without appearing in --verbose output.
    if command -v osslsigncode >/dev/null 2>&1 && command -v openssl >/dev/null 2>&1; then
        sd=$wd/sign; mkdir -p "$sd"
        pw="vyto-test-$$-secret"
        openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj "/CN=Vyto Test Signer" \
            -keyout "$sd/k.pem" -out "$sd/c.pem" >/dev/null 2>&1 &&
        openssl pkcs12 -export -inkey "$sd/k.pem" -in "$sd/c.pem" -out "$sd/c.pfx" \
            -passout "pass:$pw" >/dev/null 2>&1
        # shellcheck disable=SC2086
        out=$(VYTO_SIGN_PASS=$pw ./vytoc build tests/fixtures/win_console_app.vt $W --verbose \
              --sign "$sd/c.pfx" -o "$sd/s.exe" 2>&1)
        st=$?
        r="status $st"
        secdir=$($OD -p "$sd/s.exe" 2>/dev/null | awk '/Security Directory/{print $4}')
        [ "$st" -eq 0 ] && [ -n "$secdir" ] && [ "$secdir" != "00000000" ] &&
            osslsigncode verify -CAfile "$sd/c.pem" -in "$sd/s.exe" >/dev/null 2>&1 &&
            ./vytoc audit "$sd/s.exe" >/dev/null 2>&1 && r=ok
        win_check win_sign "$r"
        r=ok
        echo "$out" | grep -q "$pw" && r="password appeared in --verbose output"
        ls "$wd"/sign/*.pass* tests/fixtures/.vyto-cache/sign.pass* >/dev/null 2>&1 &&
            r="password file left behind"
        win_check win_sign_no_pass_leak "$r"
        # dropping --sign relinks to an unsigned exe rather than keeping the
        # signed one (the flag is part of the link stamp)
        # shellcheck disable=SC2086
        ./vytoc build tests/fixtures/win_console_app.vt $W -o "$sd/s.exe" >/dev/null 2>&1
        secdir=$($OD -p "$sd/s.exe" 2>/dev/null | awk '/Security Directory/{print $4}')
        r="still signed ($secdir)"
        { [ -z "$secdir" ] || [ "$secdir" = "00000000" ]; } && r=ok
        win_check win_sign_dropped_relinks "$r"
        # A failed signing (wrong password) must fail the build AND leave no
        # exe: the stamp already records --sign, so an unsigned exe left
        # behind would survive the next unchanged rebuild looking finished.
        # The retry with the right password must then produce a signed one.
        # shellcheck disable=SC2086
        VYTO_SIGN_PASS=wrong ./vytoc build tests/fixtures/win_console_app.vt $W \
            --sign "$sd/c.pfx" -o "$sd/f.exe" >/dev/null 2>&1
        st=$?
        r="status $st"
        if [ "$st" -ne 0 ] && [ ! -e "$sd/f.exe" ]; then
            # shellcheck disable=SC2086
            VYTO_SIGN_PASS=$pw ./vytoc build tests/fixtures/win_console_app.vt $W \
                --sign "$sd/c.pfx" -o "$sd/f.exe" >/dev/null 2>&1
            osslsigncode verify -CAfile "$sd/c.pem" -in "$sd/f.exe" >/dev/null 2>&1 && r=ok ||
                r="retry not signed"
        elif [ -e "$sd/f.exe" ]; then
            r="unsigned exe left behind"
        fi
        win_check win_sign_failure_leaves_nothing "$r"
    else
        echo "SKIP win_sign (no osslsigncode: apt install osslsigncode)"
    fi
else
    echo "SKIP win_pe_headers (no mingw gcc, objdump and windres)"
fi
# --manifest is Windows-only: on any other target it is an error, not ignored.
out=$(./vytoc build tests/fixtures/win_console_app.vt \
      --manifest tests/fixtures/win_gui_manifest.vt 2>&1)
if [ $? -ne 0 ] && echo "$out" | grep -q "describes a Windows exe"; then
    echo "PASS manifest_rejected_off_windows"
else
    echo "FAIL manifest_rejected_off_windows (got: $out)"
    fail=1
fi

exit $fail
