#!/bin/sh
# vyto/doc/pdf, read back by real PDF readers
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/pdf.sh
. "$(dirname "$0")/_prelude.sh"

# --- the writer's own checks ---
#
# tests/unit/pdf_write.vt parses the file back (xref offsets, stream
# lengths, the drawing inside) and pins widths and WinAnsi codes to Adobe's
# and Microsoft's tables. It is also run by make test-dev; it is here so
# make test always prints a verdict for this package even on a machine with
# none of the readers below.
got=$(./vytoc run tests/unit/pdf_write.vt 2>&1)
if printf '%s\n' "$got" | grep -q '^# pdf_write: .* ok$'; then
    echo "PASS pdf_unit"
else
    echo "FAIL pdf_unit"
    printf '%s\n' "$got" | grep -A2 '^not ok' | head -20
    fail=1
fi

# --- readers that share no code with the writer ---
#
# Every reader repairs a broken xref quietly: fault-injected, an offset one
# byte out passed ghostscript without a word. So the structure is judged by
# pdf_unit's own parser above, and these check what a reader makes of the
# file: the title and page count from /Info and the page tree, the text in
# order, the fonts by name, ghostscript with nothing to say, and rendered
# pixels.
pdf="$CASE_TMP/sample.pdf"
plain="$CASE_TMP/sample_plain.pdf"
out=$(./vytoc run tests/fixtures/pdf_sample.vt -- "$pdf" 2>&1)
./vytoc run tests/fixtures/pdf_sample.vt -- "$plain" plain >/dev/null 2>&1
if [ ! -s "$pdf" ] || [ ! -s "$plain" ]; then
    echo "FAIL pdf_sample (the fixture wrote no file: $out)"
    exit 1
fi
if [ "$out" = "unmapped=" ]; then
    echo "PASS pdf_sample_all_mapped"
else
    echo "FAIL pdf_sample_all_mapped ($out)"
    fail=1
fi

if command -v pdfinfo >/dev/null 2>&1; then
    info=$(pdfinfo "$pdf" 2>&1)
    if printf '%s\n' "$info" | grep -q '^Pages: *2$' &&
       printf '%s\n' "$info" | grep -q '^Title: *Sample invoice — Café$' &&
       printf '%s\n' "$info" | grep -q '^PDF version: *1.4$' &&
       ! printf '%s\n' "$info" | grep -qi 'error'; then
        echo "PASS pdf_pdfinfo"
    else
        echo "FAIL pdf_pdfinfo"; printf '%s\n' "$info" | head -20; fail=1
    fi
else
    echo "SKIP pdf_pdfinfo (no pdfinfo: apt install poppler-utils)"
fi

if command -v pdftotext >/dev/null 2>&1; then
    for f in "$pdf" "$plain"; do
        txt=$(pdftotext -layout "$f" - 2>&1)
        # in reading order, every character back as written
        want='INVOICE
To: Café Amélie (Westlands)
Description
Monthly plan, 1,000 documents — January 2027, with the “Growth”
tier’s extra branch
TOTAL
Page 2 of 2'
        order=$(printf '%s\n' "$txt" | tr -d '\f' | sed 's/^ *//; s/  .*//' | grep -v '^$' | grep -v '^INV-\|^Issued')
        if [ "$order" = "$want" ] &&
           printf '%s\n' "$txt" | grep -q '€ 1,000.00' &&
           printf '%s\n' "$txt" | grep -q 'KES 1,160.00' &&
           printf '%s\n' "$txt" | grep -q 'INV-2027-000012'; then
            echo "PASS pdf_pdftotext_$(basename "$f" .pdf)"
        else
            echo "FAIL pdf_pdftotext_$(basename "$f" .pdf)"; printf '%s\n' "$txt" | head -20; fail=1
        fi
    done
else
    echo "SKIP pdf_pdftotext (no pdftotext: apt install poppler-utils)"
fi

if command -v pdffonts >/dev/null 2>&1; then
    fonts=$(pdffonts "$pdf" 2>&1 | tail -n +3 | awk '{print $1, $2, $3, $4, $5}')
    want='Helvetica Type 1 WinAnsi no
Helvetica-Bold Type 1 WinAnsi no
Courier Type 1 WinAnsi no'
    if [ "$fonts" = "$want" ]; then
        echo "PASS pdf_pdffonts"
    else
        echo "FAIL pdf_pdffonts"; printf '%s\n' "$fonts"; fail=1
    fi
else
    echo "SKIP pdf_pdffonts (no pdffonts: apt install poppler-utils)"
fi

if command -v gs >/dev/null 2>&1; then
    for f in "$pdf" "$plain"; do
        said=$(gs -q -dNOPAUSE -dBATCH -dSAFER -sDEVICE=nullpage "$f" 2>&1); rc=$?
        if [ "$rc" = 0 ] && [ -z "$said" ]; then
            echo "PASS pdf_ghostscript_$(basename "$f" .pdf)"
        else
            echo "FAIL pdf_ghostscript_$(basename "$f" .pdf) (exit $rc)"; printf '%s\n' "$said" | head -10; fail=1
        fi
    done
else
    echo "SKIP pdf_ghostscript (no gs: apt install ghostscript)"
fi

# pixel (x, y) of a P6 file at 72 dpi as "r g b"
pixel() {
    hdr=$(head -n 3 "$1" | wc -c)
    w=$(head -n 2 "$1" | tail -n 1 | cut -d' ' -f1)
    dd if="$1" bs=1 skip=$((hdr + ($3 * w + $2) * 3)) count=3 2>/dev/null | od -An -tu1 | tr -s ' ' | sed 's/^ //; s/ $//'
}

if command -v pdftoppm >/dev/null 2>&1; then
    pdftoppm -r 72 -f 1 -l 1 "$pdf" "$CASE_TMP/page" 2>/dev/null
    ppm=$(ls "$CASE_TMP"/page*.ppm 2>/dev/null | head -n 1)
    if [ -n "$ppm" ] &&
       [ "$(pixel "$ppm" 300 140)" = "0 103 160" ] &&     # inside the blue band
       [ "$(pixel "$ppm" 300 250)" = "255 255 255" ] &&   # paper
       [ "$(pixel "$ppm" 58 302)" = "0 0 0" ]; then       # the QR's top-left finder
        echo "PASS pdf_pdftoppm_pixels"
    else
        echo "FAIL pdf_pdftoppm_pixels (band '$(pixel "$ppm" 300 140)', paper '$(pixel "$ppm" 300 250)', qr '$(pixel "$ppm" 58 302)')"
        fail=1
    fi
    if command -v zbarimg >/dev/null 2>&1; then
        pdftoppm -r 150 -f 1 -l 1 -png "$pdf" "$CASE_TMP/scan" 2>/dev/null
        code=$(zbarimg -q --raw "$CASE_TMP"/scan*.png 2>/dev/null)
        if [ "$code" = "https://example.com/pay/sample" ]; then
            echo "PASS pdf_qr_scans"
        else
            echo "FAIL pdf_qr_scans (zbarimg read '$code')"; fail=1
        fi
    else
        echo "SKIP pdf_qr_scans (no zbarimg: apt install zbar-tools)"
    fi
else
    echo "SKIP pdf_pdftoppm_pixels (no pdftoppm: apt install poppler-utils)"
fi

exit $fail
