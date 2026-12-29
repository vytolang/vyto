# Standard library map

Import paths are `vyto/<path>`. A directory import (`vyto/ui`, `vyto/db`)
resolves to the file of the same name inside it. To see a module's API, run
`grep -n '^export' lib/vyto/<path>.vt` and read the header comment. Many
packages have a README.md beside them.

**Builtins need no import:** `print panic str bytes strbytes readfile
readlines listdir file_read file_lines dir_list isdir writefile appendfile
args is_release byte_comp cthunk`.

## Text and formats

| Need | Import | Notes |
|---|---|---|
| Build a string in a loop | `vyto/util/text` | `stringBuilder(cap)`, `.append/.appendInt/.toString()`. Also `charCount`, `strip_prefix`, `equals_ignore_case`, `str_cmp` |
| printf-style / number formatting | `vyto/util/fmt` | `fixed(x, 2)`, `hex(n)`, `pad`, `commas`. Use them inside a template hole |
| Parse numbers without panicking | built in | `s.to_int_or(d)`, `s.is_int()`; `vyto/util/parse`'s `parse_int(s, out)` when no default fits |
| Validate user input | `vyto/validator` | `v.check(s).asInt().between(1, 99)` |
| Regex (PCRE2, vendored) | `vyto/regex` | `rx_test`, `rx_find_all`, `rx_replace_all`, `Regex`. Use `rx_quote` on user text |
| Unicode-correct text | `vyto/intl/unicode` | graphemes, case folding, normalization |
| JSON | `vyto/util/json` | `json_parse` → `JsonValue` (`.get/.at/.asInt/.asString/.isNull`), `jobj/jarr/jstr/jint` + `.stringify()` |
| CSV, XML, TOML, INI | `vyto/util/csv`, `/xml`, `/toml`, `/ini` | TOML and INI parse into the JSON tree |
| HTML escaping / generation | `vyto/util/html` | Apps escape by hand with `StringBuilder` for speed |
| HTML **parsing** (as a browser does) | package `vyto-html/html` (not stdlib: github.com/vytolang/vyto-html) | `html_parse`, `html_parse_fragment`, `HtmlNode` walk/edit/`inner_html`. Never parse HTML with regex or `html_strip_tags`; to sanitise, vytoweb's `lib/sanitize` |
| Markdown → HTML | `vyto/util/markdown` | |
| URL parse / encode | `vyto/util/url` | |
| MIME, base64, multipart | `vyto/util/mime` | |
| UUID v4/v7 | `vyto/util/uuid` | |
| Logging | `vyto/util/log` | levelled, JSON-lines sink |
| Sorting helpers | `vyto/util/sort` | `sort_by`, `index_of_by`; string order is the built-in `a.compare(b)` (`str_cmp` is in `vyto/util/text`, re-exported here) |
| i18n: numbers, dates, plurals | `vyto/intl` | ICU; binaries must be built (`native/build-*.sh`) |

## Files, OS, time, processes

| Need | Import | Notes |
|---|---|---|
| Whole-file read/write | builtins | `readfile` **panics** on a bad path, `file_read` returns `null`; `writefile`'s `bool` must be used |
| Handles, buffered I/O, paths | `vyto/io/file` | `file_exists`, `file_mkdirs`, `path_join`, `bufReader`, `bufWriter`, `file_open` |
| Huge files, zero-copy | `vyto/mmap` | `byte[]` views; `vyto/mmap/decode` reads numbers out |
| App data folders (assets/conf) | `vyto/asset` | also embedded assets via `vytoc --with-assets` |
| Env, cwd, exit, run a command | `vyto/os` | `getenv`, `getenvOr`, `exit`, `run`, `capture`, `runArgs`, `homeDir`, `platform`, `cpuCount` |
| Clocks, sleep, stopwatch | `vyto/util/time` | `monoMs` (from boot), `unixSec`, `sleepMs`, `Timer` |
| Calendar dates | `vyto/util/date` | |
| CLI flags and subcommands | `vyto/cli` | `new Cli(name, about)`, `.flag/.option/.intOption/.positional`, `parse(args())`. `vyto/cli/ask` prompts |
| One poll loop (fds + timers) | `vyto/os/reactor` | `onSignal` routes a signal into the loop |
| Notice SIGTERM/SIGINT in a polling loop | `vyto/os/signal` | `signal_watch`, `signal_take`, `SIGTERM`, `SIGINT`; a `vyto/net/server` drains on them by itself |
| CPU parallelism | `vyto/os/worker` | pre-forked worker pool. There are no threads in the language |
| Terminal: raw keys, ANSI | `vyto/terminal`, `/ansi`, `/prompt` | restore the terminal from panic and Ctrl+C too |

## Data and maths

| Need | Import | Notes |
|---|---|---|
| Deque, heap, LRU, ring, bitset, any-key hash map/set, slab | `vyto/coll/<name>` | `Map` only takes string keys; `HashMap<K, V>` takes any |
| Trie, DSU, Fenwick, segment tree, Bloom, graph, skiplist, intervals | `vyto/ds/<name>` | backed by flat arrays |
| Columnar tables (CSV/NDJSON, groupby, join) | `vyto/data/frame` | `loadCsv(path, header)`. The pattern to copy for bulk data |
| Math, stats, matrices, RNG | `vyto/math`, `/stats`, `/algebra`, `/random`, `/securerandom` | |
| Fast non-crypto hash, checksums | `vyto/hash` | |
| Hashing, AEAD, KDF / passwords / P-256 / TLS | `vyto/crypto`, `/argon2`, `/ecc`, `/openssl` | |
| Compression (zlib, vendored) | `vyto/compress` | DEFLATE, zlib, gzip |
| Geometry values, 2D paths | `vyto/geom`, `vyto/geom/path` | |
| Geodesy, GeoJSON, tiles | `vyto/geo` | |
| Reactive signals | `vyto/reactive` | `sig_int(rt, 0)`, and `win.watch(...)` in the UI |

## Databases and network

| Need | Import | Notes |
|---|---|---|
| SQL, any engine | `vyto/db` | `new Db(driver)`, `select/insert/update/deleteFrom` builders, `db.raw(sql, params)`, `db.begin()` |
| SQLite (vendored) | `vyto/db/sqlite` | `sqlite(path)`, `sqliteMemory()`, `sqliteBackup` |
| PostgreSQL / MySQL | `vyto/db/pgsql`, `vyto/db/mysql` | pure-Vyto wire protocols |
| DDL | `vyto/db/schema` (re-exported by `vyto/db`) | `table("t").ifNotExists()`, `.id()`, `.text()` |
| HTTP client | `vyto/net/http` | `http_get(url).header(k, v).send()` → `.status() .ok() .text() .json()`. Uses system libcurl on Linux/macOS. For a URL someone outside chose (a customer's webhook): `.publicOnly()` refuses loopback/private/link-local addresses at connect time (`.blocked()`), `host_is_public(host)` checks one up front. `.maxResponseBytes(n)` stops reading an answer at `n` bytes (`.truncated()`), so such a server cannot fill memory. **Android: `vyto/mobile/android/net`** |
| Send email (SMTP) | `vyto/net/smtp` | `new Smtp("smtp://host:587")`, `.login(u, p)`, `.send(sender, recipients, message)` → `SmtpResult` (`ok`, `reply`, `error`). STARTTLS required by default; the caller composes the RFC 5322 message. One `Smtp` keeps its connection between sends (`close()` says QUIT); keep one per mailer, not one per message. Not on Windows (vendored curl has no SMTP) |
| HTTP server | `vyto/net/server` | `server(port)`, `.get/.post("/x/:id", (req, res) => ...)`, `.run()` |
| TCP/UDP sockets | `vyto/net/socket` | |
| io_uring (Linux) | `vyto/net/uring` | `new Ring(entries, cq:, files:)`, `provideBuffers`, `accept/recv/send/closeSlot` with a 64-bit tag, `wait` + `reap`. For a hand-rolled server loop; `vyto/net/server` is the ordinary choice |
| Network adapters: kind, IPv4, subnet | `vyto/net/ifaces` | `netIfaces()`; a snapshot, every platform |
| WebSocket client | `vyto/net/websocket` | `ws_connect(url)` / `ws_connect_with(url, protocols)` → `WebSocket` or null; `.sendText`, `.recv()` (blocking; answers pings), `.close(code)`. `wss://` is `vyto/net/websocket/wss` (`wss_connect`, links libssl) |
| WebSocket server | `vyto/net/websocket/server` | `new WebSocketServer(handler)` (a `WsHandler` with `on_open/on_text/on_binary/on_close`), then `hub.accept(req, res)` in a `vyto/net/server` route. Thousands per worker in the server's own loop; `broadcastText`, `WsLimits`. Same-origin by default (`withOrigins`, `allowAnyOrigin`); a handler pointing back at the hub needs `weak` |
| Interfaces, Wi-Fi, raw frames | `vyto/net/link`, `/wifi`, `/raw` | Linux |

## UI and media

| Need | Import | Notes |
|---|---|---|
| Widgets, layout, windows | `vyto/ui` | `Window`, `Column`, `Row`, `Label`, `Button`, `TextField`, `ScrollView`, `ListView`… Read `lib/vyto/ui/README.md` first |
| Big tables (millions of rows) | `vyto/ui/datatable` | virtualized |
| Charts | `vyto/ui/chart` | |
| Dialogs, confirm, panels | `vyto/ui/dialog`, `vyto/ui/feedback` | |
| Skins | `vyto/ui` (`skin_ios`, `theme_ios`, …) | `vyto/ui/skins/*` |
| Anti-aliased rich rendering | `vyto/gfx` | blend2d; must be built first (`lib/vyto/gfx/native/build-blend2d.sh`). Tests skip silently without it |
| Raw pixel window, no widgets | `vyto/surface`, `vyto/surface/ttf` | lean tier; TrueType text in pure Vyto |
| OS file dialogs, message boxes | `vyto/desktop` | plus `/menu`, `/notify`, `/print`, `/secret`, `/service`, `/channel` |
| Windows native look / installer | `vyto/win/d2d`, `vyto/win/manifest`, `vytoc build --installer` | |
| Images: write / decode | `vyto/media/image` | stb, vendored. `vyto/media/image/decode` is the blend2d route |
| Audio playback / alert sounds | `vyto/media/audio`, `vyto/media/audio/cue` | opening the device takes about 0.5 s, so do it at startup |
| QR / barcodes | `vyto/media/qr`, `vyto/media/barcode` | pure Vyto |
| PDF files (invoices, reports) | `vyto/doc/pdf` | pure Vyto; standard fonts (WinAnsi), `wrap`/`width_of`, lines, boxes, QR, pictures |
| Animation clock | `vyto/anim` | outside the toolkit; inside it, `vyto/ui/anim` `Tween` |
| Software 3D | `vyto/raster3d` | |
| Android app | `vyto/mobile/android/*` | `ui`, `net`, `intl`, `storage`, `notify`, `haptics`, `manifest`… |
| Hardware: serial, USB, GPIO, I2C, SPI, camera, sensors, power | `vyto/hw/<name>` | Linux, mostly; serial, power and USB also on Windows |

## Testing

| Need | Import | Notes |
|---|---|---|
| Unit tests on values | `vyto/dev/test` | see `tests/unit/` for the shape |
| Objects alive per type (leaks, cycles) | `vyto/dev/objstats` | `obj_live("Node")`, `obj_stats_print()`; or `VYTO_OBJSTATS=exit` / `kill -USR1` with no code |
| UI render snapshots | `vyto/gfx/snapshot` | needs blend2d |
| Golden tests | (convention) | `examples/NN_name.vt` + `.expected` stdout diff. Never print a raw float or a time |
