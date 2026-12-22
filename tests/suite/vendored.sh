#!/bin/sh
# the vendored SQLite, zlib and miniaudio trees match upstream
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/vendored.sh
. "$(dirname "$0")/_prelude.sh"

# --- the vendored SQLite tree is byte-identical to what upstream shipped ---
# A local edit inside native/src/sqlite3/ would be silently reverted by the next
# refresh, so it is an error rather than a warning. Local changes belong in
# db_shim.c or sqlite_config.h.
if sh lib/vyto/db/sqlite/native/refresh-sqlite.sh --verify >/dev/null 2>&1; then
    echo "PASS db_vendored_sqlite_unmodified"
else
    echo "FAIL db_vendored_sqlite_unmodified (native/src/sqlite3/ has been edited)"
    fail=1
fi

# --- vyto/compress: the vendored zlib tree is byte-identical to upstream ---
# Same reasoning as the SQLite check above. Local changes belong in zlib_shim.c
# or zlib_config.h, both of which survive a refresh.
if sh lib/vyto/compress/native/refresh-zlib.sh --verify >/dev/null 2>&1; then
    echo "PASS compress_vendored_zlib_unmodified"
else
    echo "FAIL compress_vendored_zlib_unmodified (native/src/zlib/ has been edited)"
    fail=1
fi
# vyto/net's windows-x64 curl + mbedTLS + CA bundle: same rule. Build options
# belong in refresh-curl.sh (curl_config.h is generated from them) or
# vyto_mbedtls_user.h; glue in native/windows-x64/src/vnet_*.c.
if sh lib/vyto/net/native/refresh-curl.sh --verify >/dev/null 2>&1; then
    echo "PASS net_vendored_curl_unmodified"
else
    echo "FAIL net_vendored_curl_unmodified (native/windows-x64/ differs from refresh-curl.sh's output)"
    fail=1
fi

# --- vyto/media/audio: the vendored miniaudio header is byte-identical ---
# Same reasoning as the SQLite check. Local configuration belongs in
# audio_config.h, never in native/src/miniaudio/.
if sh lib/vyto/media/audio/native/refresh-miniaudio.sh --verify >/dev/null 2>&1; then
    echo "PASS audio_vendored_miniaudio_unmodified"
else
    echo "FAIL audio_vendored_miniaudio_unmodified (native/src/miniaudio/ has been edited)"
    fail=1
fi

exit $fail
