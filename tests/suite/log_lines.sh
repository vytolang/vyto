#!/bin/sh
# vyto/util/log: several processes logging into one place
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/log_lines.sh
#
# A pre-fork server's workers share the supervisor's stdout, and systemd gives
# every process of a unit one journal stream. While records went through
# stdio's buffer, each process wrote it out in 4096-byte blocks wherever a block
# ended, so the processes' blocks interleaved mid-line: under load an access
# log's lines arrived torn (found 2026-12-27 by a benchmark counting them). Each
# record is now one write(2), or a batch of whole records is (batched()). This
# runs four writers at once into a shared file, through a pipe, batched, and
# through toFile (four separate appending opens), and requires every line
# whole, once.
. "$(dirname "$0")/_prelude.sh"

T=$CASE_TMP
N=3000
if ! ./vytoc build tests/fixtures/log_lines.vt -o "$T/log_lines" > "$T/build.log" 2>&1; then
    echo "FAIL log_lines_build"; cat "$T/build.log"; exit 1
fi
B=$T/log_lines

# check NAME FILE EXPECTED_LINES: every line is a whole record, and each
# (writer, index) appears the expected number of times.
check() {
    bad=$(awk -v n="$N" '
        !/^INFO  w[1-4]: rec id=[1-4] i=[0-9][0-9][0-9][0-9][0-9] pad=x{196}$/ { torn++ ; next }
        { k = $4 " " $5; seen[k]++ }
        END {
            whole = 0; for (k in seen) whole += seen[k]
            printf "%d torn, %d whole, %d distinct", torn + 0, whole, length(seen)
        }' "$2")
    want="0 torn, $3 whole, $((4 * N)) distinct"
    if [ "$bad" = "$want" ]; then
        echo "PASS $1"
    else
        echo "FAIL $1: $bad (want $want)"
        fail=1
    fi
}

# one shared file description, no O_APPEND: the pre-fork server's case
( "$B" 1 $N & "$B" 2 $N & "$B" 3 $N & "$B" 4 $N & wait ) > "$T/shared.log"
check log_lines_shared_stdout "$T/shared.log" $((4 * N))

# a pipe, as to the journal or a log shipper
( "$B" 1 $N & "$B" 2 $N & "$B" 3 $N & "$B" 4 $N & wait ) | cat > "$T/piped.log"
check log_lines_through_pipe "$T/piped.log" $((4 * N))

# batched: whole records collected up to 4096 bytes and written together
( "$B" 1 $N - batch & "$B" 2 $N - batch & "$B" 3 $N - batch & "$B" 4 $N - batch & wait ) | cat > "$T/batched.log"
check log_lines_batched "$T/batched.log" $((4 * N))

# The batches themselves: at most 4096 bytes each (a pipe interleaves a bigger
# write only when it happens to be full, so the check above alone catches a
# missing cap only some of the time), and far fewer writes than records.
if command -v strace > /dev/null 2>&1; then
    strace -f -e trace=write -e signal=none -o "$T/strace.txt" "$B" 1 200 - batch > /dev/null 2>&1
    sizes=$(awk -F'= ' '/^[0-9]+ +write\(1,/ { n++; if ($NF + 0 > max) max = $NF + 0 } END { print n + 0, max + 0 }' "$T/strace.txt")
    set -- $sizes
    if [ "$1" -gt 0 ] && [ "$1" -lt 40 ] && [ "$2" -le 4096 ]; then
        echo "PASS log_lines_batch_writes ($1 writes for 200 records, largest $2 bytes)"
    else
        echo "FAIL log_lines_batch_writes: $1 writes for 200 records, largest $2 bytes (want under 40, at most 4096)"
        fail=1
    fi
else
    echo "SKIP log_lines_batch_writes (no strace)"
fi

# toFile: four processes open the one path themselves; it appends, so a
# second round adds to the first instead of truncating it
F=$T/tofile.log
rm -f "$F"
for round in 1 2; do
    "$B" 1 $N "$F" & "$B" 2 $N "$F" & "$B" 3 $N "$F" & "$B" 4 $N "$F" & wait
done
check log_lines_tofile_appends "$F" $((8 * N))

exit $fail
