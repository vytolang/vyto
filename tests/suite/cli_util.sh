#!/bin/sh
# vyto/cli, for-in and Map semantics, vyto/util/*, vyto/net/socket
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/cli_util.sh
. "$(dirname "$0")/_prelude.sh"

# --- vyto/cli: accepted flag/option/operand/subcommand syntax (pure Vyto) ---
got=$(./vytoc run tests/fixtures/cli_parse.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/cli_parse.expected)" ]; then
    echo "PASS cli_parse"
else
    echo "FAIL cli_parse"
    echo "--- expected ---"; cat tests/fixtures/cli_parse.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/cli: every rejection path. Reaching the end is the assertion — the
#     same inputs through to_int/to_float abort the process (pure Vyto) ---
got=$(./vytoc run tests/fixtures/cli_errors.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/cli_errors.expected)" ]; then
    echo "PASS cli_errors"
else
    echo "FAIL cli_errors"
    echo "--- expected ---"; cat tests/fixtures/cli_errors.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- for-in holds its array at +1: reassigning the iterated variable inside
#     the body must not free the array under the loop (was a use-after-free) ---
got=$(./vytoc run tests/fixtures/forin_hold.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/forin_hold.expected)" ]; then
    echo "PASS forin_hold"
else
    echo "FAIL forin_hold"
    echo "--- expected ---"; cat tests/fixtures/forin_hold.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- builtin Map: contents and INSERTION ORDER against a parallel-array model,
#     over a seeded random mix of set/remove/has/get_or/clear, plus merge and
#     re-insert rules. Order is a documented guarantee since the compact-dict
#     rewrite (vyto_rt.h, above VtMapEntry); fault injection confirmed this
#     fails both on a broken backward-shift delete and on reversed keys() ---
got=$(./vytoc run tests/fixtures/map_order.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/map_order.expected)" ]; then
    echo "PASS map_order"
else
    echo "FAIL map_order"
    echo "--- expected ---"; cat tests/fixtures/map_order.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/cli/ask under a pipe. The interactive path cannot be golden-tested
#     (prompting exists to react to a human), but the piped one can, and it is
#     the path scripts, cron and CI take: every helper must return its fallback
#     instead of blocking, and fill() must leave the original error alone. A
#     regression here hangs a pipeline forever with no output saying why ---
got=$(./vytoc run tests/fixtures/cli_ask.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/cli_ask.expected)" ]; then
    echo "PASS cli_ask"
else
    echo "FAIL cli_ask"
    echo "--- expected ---"; cat tests/fixtures/cli_ask.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/cli: generated --help, byte for byte (pure Vyto) ---
got=$(./vytoc run tests/fixtures/cli_help.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/cli_help.expected)" ]; then
    echo "PASS cli_help"
else
    echo "FAIL cli_help"
    echo "--- expected ---"; cat tests/fixtures/cli_help.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/util/url: parsing, encoding, query strings, and the RFC 3986 §5.4
#     reference-resolution examples (pure Vyto) ---
got=$(./vytoc run tests/fixtures/url_parse.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/url_parse.expected)" ]; then
    echo "PASS url_parse"
else
    echo "FAIL url_parse"
    echo "--- expected ---"; cat tests/fixtures/url_parse.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/util/mime: base64 (RFC 4648 §10 vectors), quoted-printable, media
#     types, extension lookup and multipart (pure Vyto) ---
got=$(./vytoc run tests/fixtures/mime_codec.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/mime_codec.expected)" ]; then
    echo "PASS mime_codec"
else
    echo "FAIL mime_codec"
    echo "--- expected ---"; cat tests/fixtures/mime_codec.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/util/uuid: format/parse against fixed vectors, plus properties of a
#     few thousand generated values. The one vyto/util module with a native
#     shim, so unlike its siblings this one links C (getrandom/urandom) ---
got=$(./vytoc run tests/fixtures/uuid_format.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/uuid_format.expected)" ]; then
    echo "PASS uuid_format"
else
    echo "FAIL uuid_format"
    echo "--- expected ---"; cat tests/fixtures/uuid_format.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/util/csv: the RFC 4180 grammar (quotes, embedded delimiters and
#     newlines), dialects, sniffing, writer quoting, and the file round trip.
#     Writes under /tmp, not the repo (pure Vyto) ---
got=$(./vytoc run tests/fixtures/csv_parse.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/csv_parse.expected)" ]; then
    echo "PASS csv_parse"
else
    echo "FAIL csv_parse"
    echo "--- expected ---"; cat tests/fixtures/csv_parse.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/util/xml: the pull reader's token stream, namespace scoping, entity
#     decoding, the DOM's search methods, serialization, every error path
#     (pure Vyto) ---
got=$(./vytoc run tests/fixtures/xml_parse.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/xml_parse.expected)" ]; then
    echo "PASS xml_parse"
else
    echo "FAIL xml_parse"
    echo "--- expected ---"; cat tests/fixtures/xml_parse.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/util/toml: the whole v1.0 grammar, the documented deviations
#     (dates as strings, integers as floats), errors, encoder round trip.
#     Results print as JSON because a TOML document *is* a JsonValue here ---
got=$(./vytoc run tests/fixtures/toml_parse.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/toml_parse.expected)" ]; then
    echo "PASS toml_parse"
else
    echo "FAIL toml_parse"
    echo "--- expected ---"; cat tests/fixtures/toml_parse.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/util/ini: sections, both separators, both comment characters,
#     quoting, nested mode, errors, encoder round trip (pure Vyto) ---
got=$(./vytoc run tests/fixtures/ini_parse.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/ini_parse.expected)" ]; then
    echo "PASS ini_parse"
else
    echo "FAIL ini_parse"
    echo "--- expected ---"; cat tests/fixtures/ini_parse.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/util/html: the escapers (every case is a string that would be an
#     injection unescaped), the entity decoder, the builder and its error
#     paths, the one-shot helpers (pure Vyto) ---
got=$(./vytoc run tests/fixtures/html_escape.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/html_escape.expected)" ]; then
    echo "PASS html_escape"
else
    echo "FAIL html_escape"
    echo "--- expected ---"; cat tests/fixtures/html_escape.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/util/markdown: block structure, inline spans, the tree shape, and
#     the documented exclusions (raw HTML is escaped, not forwarded) ---
got=$(./vytoc run tests/fixtures/markdown_render.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/markdown_render.expected)" ]; then
    echo "PASS markdown_render"
else
    echo "FAIL markdown_render"
    echo "--- expected ---"; cat tests/fixtures/markdown_render.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/util/log: levels, both formats, fields and context, escaping,
#     timestamps, the file sink. Every logger pins its clock with fixedTime(),
#     which is the only reason a logging module is golden-testable ---
got=$(./vytoc run tests/fixtures/log_format.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/log_format.expected)" ]; then
    echo "PASS log_format"
else
    echo "FAIL log_format"
    echo "--- expected ---"; cat tests/fixtures/log_format.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

# --- vyto/net/socket: a plain listen is refused on a port already listened on,
#     and a restarted server rebinds at once past TIME_WAIT. The refusal half
#     is what Windows got wrong (SO_REUSEADDR there shares the port); Linux
#     guards the rebind half, which fault injection showed it catches. The
#     Windows half runs in run.ps1 (Wine follows Linux rules) ---
got=$(./vytoc run tests/fixtures/listen_taken.vt 2>&1)
if [ "$got" = "$(cat tests/fixtures/listen_taken.expected)" ]; then
    echo "PASS listen_taken"
else
    echo "FAIL listen_taken"
    echo "--- expected ---"; cat tests/fixtures/listen_taken.expected
    echo "--- got ---"; printf '%s\n' "$got"
    fail=1
fi

exit $fail
