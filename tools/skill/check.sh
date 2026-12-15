#!/bin/sh
# Compile every complete program in the vyto skill, so the skill cannot drift
# from the language it describes.
#
# A ```vyto block that contains `fn main(` is a complete program and must
# build. Any other block is a fragment and is skipped. Programs are built, not
# run: some open windows, sockets or files.
#
#   sh tools/skill/check.sh            # from the repo root, after `make`

set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
VYTOC="$ROOT/vytoc"
SKILL="$ROOT/tools/skill/vyto"
WORK=$(mktemp -d "${TMPDIR:-/tmp}/vyto-skill.XXXXXX")
trap 'rm -rf "$WORK"' EXIT

[ -x "$VYTOC" ] || { echo "check.sh: build vytoc first (make)" >&2; exit 2; }

pass=0; fail=0
for md in "$SKILL"/*.md; do
    base=$(basename "$md" .md)
    # Split the file's ```vyto blocks into $WORK/<file>_<n>.vt, keeping the
    # starting line number of each so a failure points back into the doc.
    awk -v dir="$WORK" -v base="$base" '
        /^```vyto[[:space:]]*$/ { inb = 1; n++; start = NR + 1; body = ""; next }
        inb && /^```/ {
            inb = 0
            if (body ~ /fn main\(/) {
                f = sprintf("%s/%s_%02d.vt", dir, base, n)
                printf "%s", body > f; close(f)
                print f "\t" start
            }
            next
        }
        inb { body = body $0 "\n" }
    ' "$md" > "$WORK/$base.list"

    while IFS="$(printf '\t')" read -r vt line; do
        [ -n "$vt" ] || continue
        if "$VYTOC" build "$vt" -o "${vt%.vt}.bin" > "${vt%.vt}.log" 2>&1; then
            pass=$((pass + 1))
        else
            fail=$((fail + 1))
            echo "FAIL $base.md:$line"
            sed 's/^/    /' "${vt%.vt}.log" | head -15
        fi
    done < "$WORK/$base.list"
done

echo "skill snippets: $pass built, $fail failed"
[ "$fail" -eq 0 ]
