# vyto/media/barcode — EAN-13 and Code 128 encoder

Pure Vyto, no native code, imports nothing: freestanding-safe and identical on
every target.

```vyto
import { ean13_modules, code128_modules, bar_runs } from "vyto/media/barcode";

let m = ean13_modules("590123412345");     // check digit added: 5901234123457
if (m.len == 0) { m = code128_modules("SKU-0042"); }
let r = bar_runs(m);                         // [start, width, start, width, ...]
for (let i in 0..(r.len / 2)) {
    // fill a bar r[2i] modules in, r[2i+1] modules wide
}
```

| API | |
|---|---|
| `ean13_modules(code): bool[]` | 95 modules for 12 digits (check added) or 13 with a right check digit; `[]` otherwise |
| `ean13_full(code): string` | the 13 digits it encodes, `""` when it would refuse |
| `ean13_check(d12): int` / `ean13_valid(code): bool` | the check digit; -1 when not 12 digits |
| `code128_modules(text): bool[]` | printable ASCII (32–126); `[]` otherwise |
| `code128_values(text): int[]` | the symbol values, start and checksum included |
| `bar_runs(m): int[]` | the bars as flattened `(start, width)` pairs, in modules |

Code 128 uses set B for text and set C for runs of four or more digits (and
for a text that is all digits, an even number of them), which halves their
width. Sets A (control characters) and FNC codes (GS1-128) are not
implemented.

No quiet zone is included. Leave **10 modules of space each side** when you
draw it (EAN-13 strictly wants 11 left, 7 right). A module of 0.33 mm is
EAN-13's nominal size; anything from about 0.25 mm prints and scans on an
office laser.

Drawing is the caller's job on purpose: a Painter fills rects, a PDF fills
boxes, a thermal printer has its own barcode commands.

## Tests

- `tests/unit/barcode_encode.vt` (`make test-dev`): the tables against the
  standards' own structure (every Code 128 symbol 11 modules with even bars,
  all 107 different; EAN-13's R and G sets written out and compared with what
  the encoder derives from L), published check digits, worked checksums, and
  a read-back of every symbol through a decoder written from those rules.
- What none of that proves is that a real scanner reads the printed bars:
  print one and scan it. Done 2026-12-05: EAN-13 and Code 128 symbols drawn
  into a PDF read correctly with a phone scanner.
