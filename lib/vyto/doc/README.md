# vyto/doc — documents

Files that people read: PDF now, others later. Like `vyto/media`, this is a
namespace, not a module: there is no `doc.vt`. Import a child by its full path.

| Module | What it gives you | Native |
|--------|-------------------|:------:|
| [`vyto/doc/pdf`](pdf/README.md) | PDF writer: text in the standard fonts, wrapping by real widths, lines, boxes, QR codes, pictures, any number of pages | none (`vyto/compress` for deflate) |

Each module is its own package directory, so a program that writes a PDF links
only what that needs.
