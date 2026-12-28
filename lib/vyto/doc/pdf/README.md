# vyto/doc/pdf — write PDF files

Pure Vyto. A page of text is a couple of KB, nothing is embedded, and every
PDF reader opens it.

```vyto
import { Pdf, HELVETICA, HELVETICA_BOLD } from "vyto/doc/pdf";

let doc = new Pdf();
doc.title = "Invoice INV-0012";
let p = doc.a4();
p.font(HELVETICA_BOLD, 18.0);
p.text(56.0, 80.0, "INVOICE");
p.font(HELVETICA, 10.0);
p.text_right(539.0, 80.0, "KES 1,160.00");
p.line(56.0, 90.0, 539.0, 90.0, 0.5);
let y = 110.0;
for (let ln in p.wrap(note, 300.0)) {
    p.text(56.0, y, ln);
    y += p.line_height();
}
if (!doc.save("invoice.pdf")) { print(doc.error()); }
```

**Coordinates** are points (1/72 inch) from the page's **top-left**, y down.
A text's y is its baseline. `MM` is points per millimetre.

## API

| Call | What |
|---|---|
| `new Pdf()` | a document. Fields: `title`, `author`, `subject`, `creator`, `created` (Unix seconds; -1 means when `bytes()` runs), `compress` (default true) |
| `doc.a4()`, `doc.a5()`, `doc.letter()`, `doc.page(w, h)` | a new page at the end |
| `doc.image(w, h, pixels)` | add a picture, `i32[]` of 0xAARRGGBB (the layout of `vyto/media/image`'s `Image.pixels`); returns an id, -1 when refused. Alpha becomes a soft mask; stored once however many pages draw it |
| `doc.bytes()` | the file, or `null` when `doc.error()` says why |
| `doc.save(path)` | write it; false when it could not |
| `doc.error()` | "" while the document can be written |
| `doc.unmapped()` | characters that had no glyph and printed as `?` |
| `doc.limit_bytes(n)` | lower the size limit (it can only go down) |
| `p.font(f, size)` | `HELVETICA`, `HELVETICA_BOLD`, `HELVETICA_OBLIQUE`, `HELVETICA_BOLD_OBLIQUE`, `COURIER`, `COURIER_BOLD` |
| `p.color(rgb)`, `p.stroke_color(rgb)` | 0xRRGGBB; fill is for text, `fill_rect` and `qr`, stroke for `line` and `rect` |
| `p.text(x, y, s)` | returns where the text ends, for a run that goes on in another font |
| `p.text_right(x, y, s)`, `p.text_center(x, y, s)` | ending at x, centred on x |
| `p.width_of(s)`, `p.line_height()`, `p.cap_height()` | measured with the font's real widths |
| `p.wrap(s, width)` | lines no wider than `width`: at spaces, inside a word only when it alone is too wide, always at `\n` |
| `p.line(x1, y1, x2, y2, lw)`, `p.rect(x, y, w, h, lw)`, `p.fill_rect(x, y, w, h)` | |
| `p.qr(q, x, y, module)` | a `vyto/media/qr` symbol, `module` points a module. Leave the 4-module quiet zone yourself |
| `p.image(id, x, y, w, h)` | a picture from `doc.image` in that box |

## Text and fonts

The fonts are the PDF **standard fonts**, which readers carry themselves, so
nothing is embedded. Their character set is **WinAnsi** (Windows-1252):
Latin-1 plus `€ ‘ ’ “ ” – — … • ™ Š š Ž ž Œ œ Ÿ` and a few more. Text is UTF-8
as everywhere in Vyto. A character WinAnsi has no slot for prints as `?` and
is listed by `doc.unmapped()`, so a caller can notice instead of shipping
question marks. The minus sign U+2212 prints as a hyphen; tab as a space.

Widths are Adobe's own (`metrics.vt`, generated from the Core 14 AFM files by
`tools/afm_widths.py`, under Adobe's notice), so `width_of`, `wrap` and
`text_right` measure what the reader draws.

**Not yet:** embedded TrueType fonts (Inter, any script beyond WinAnsi). That
is the planned second phase: a subset font with a ToUnicode map, behind the
same `Page` calls.

## The file

PDF 1.4. An xref of exact byte offsets, content streams deflated through
`vyto/compress` (`doc.compress = false` keeps them readable), pictures
deflated with their alpha as a grey `/SMask`. The same calls and the same
`created` give the same bytes.

**Bounded:** at most `MAX_PAGES` (1000) pages, `MAX_BYTES` (64 MiB) of drawing
and pictures, `MAX_IMAGE_SIDE` (8000) pixels a side. Past one, the document
records why, stops drawing, and `bytes()` returns null. A server rendering a
document for a request can lower the byte limit with `doc.limit_bytes(n)`.

## Tests

- `tests/unit/pdf_write.vt` (`make test-dev`, and in `make test` through the
  topic file): reads the file back with its own parser (every xref offset
  lands on its object, every `/Length` is exact, the drawing inflates to what
  was asked), widths against Adobe's AFM, WinAnsi against the Windows-1252
  table, wrapping, the limits. Fault-injected: an xref offset one byte out, a
  stream length one byte out, escaping dropped and bold widths ignored are
  each caught.
- `tests/suite/pdf.sh` (`make test`): a two-page sample read by `pdfinfo`,
  `pdftotext` (the text back in order, € and curly quotes included),
  `pdffonts`, ghostscript (silent) and `pdftoppm` (pixels of the filled band,
  the paper and the QR's finder), and `zbarimg` on the QR when it is
  installed. Each missing tool is a named SKIP. Readers repair a bad xref
  without a word, which is why the unit parser is the check of record.
