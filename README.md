# Vyto [Experimental]

A small, statically typed language with JavaScript-like syntax and Turbo
Pascal's soul: units with separate compilation, records and classes with
virtual dispatch, deterministic reference-counted memory, first-class C FFI,
and near-instant compiles via C transpilation. Designed as a foundation for
building cross-platform UI toolkits.

```js
class Button extends Widget {
    onClick: fn(Button);
    override fn draw(indent: string) { print(indent + "[ " + this.label + " ]"); }
}

fn main() {
    let ok = new Button("btn-ok", "OK");
    ok.onClick = (b) => print("clicked: " + b.label);
    ok.click();
}   // deterministic teardown: deinit runs here
```

## Real apps

**A desktop GUI** — [apps/todo](apps/todo/) is a working X11 todo manager
written entirely in Vyto: a mini widget toolkit (virtual dispatch, closure
event handlers, weak parent refs), vytobind-generated Xlib bindings, two native
packages, file persistence, and deterministic display teardown via `deinit`.
AddressSanitizer-clean across full interactive sessions.

```sh
cd apps/todo && ../../vytoc run todo.vt
```

**A web server** — [apps/hackernews](apps/hackernews/) serves a Hacker News
reader as plain HTML over `vyto/net/server`: feeds, a story with its comment
thread, user profiles. ~700 lines, no JavaScript, no build step, no assets —
the browser fetches one page and one stylesheet. The server pre-forks over
`SO_REUSEPORT` with one reactor per worker and a supervisor that re-forks
whatever dies; upstream is the Algolia HN API behind a TTL cache, so a browsing
session makes one request per *uncached* page view and no more.

```sh
./vytoc run apps/hackernews/hackernews.vt      # http://127.0.0.1:8080
```

**A phone app** — [apps/hn_android](apps/hn_android/) is the same reader as a
native Android app, and it runs on a real device (Redmi Note 9S, Android 12,
arm64-v8a). A feed with six tabs, a story screen with its full comment tree,
links opened in the browser, pull-to-refresh, pagination and a working system
Back key. ~1600 lines of Vyto, **no Java in the app itself, no Gradle, no
Kotlin, no AndroidX** — a 1.6 MB apk from a twelve-step shell script. Every
screen is drawn by `vyto/ui` through `android.graphics.Canvas`; nothing in it is
an `android.widget`.

The two Hacker News apps share an API client and nothing else, which is the
point: one is a pre-forking HTTP server, the other a touch UI on a phone, and
the same language and stdlib cover both.

## Quick start

```sh
make                              # builds ./vytoc (plain C99, zero deps)
./vytoc run examples/05_widgets.vt
make test                         # runs all examples against golden output
```

`vytoc build file.vt` compiles to `.vyto-cache/<name>` next to the source.
Generated C is human-readable — look inside `.vyto-cache/`.

Objects compiled from the runtime and from native packages' C are shared across
the whole tree in `.vyto-cache/obj/`, keyed on content, so a package like
`vyto/regex` (30 vendored PCRE2 sources) is compiled once rather than once per
directory you build from. `make clean-cache` clears everything;
`VYTO_OBJ_CACHE=off` disables sharing. See
[docs/getting-started.md](docs/getting-started.md) for the details.

## Build a standalone executable

`vytoc run` builds and runs in one step. To produce a distributable binary,
use `vytoc build` — optionally with `-o` to choose the output path and
`--release` for the optimized (`cc -O2`) build:

```sh
./vytoc build apps/snake/snake.vt --release -o snake   # → ./snake
./snake                                                 # run it directly
```

The result is a **self-contained native executable**: the Vyto runtime (ref
counting, strings, arrays, the surface shim) is statically compiled in — there
is no `libvyto.so` to ship. It depends only on the platform's own libraries
(libc, plus e.g. libX11 for a GUI app), so you can copy it anywhere and run it
without `vytoc` installed. A GUI app like snake lands around 48 KB; `strip` (or
`--cc 'cc -s'`) trims it further.

**Dead-code stripping is automatic.** Vyto compiles each `.vt` file as one
translation unit with no symbol-level tree-shaking, so importing a single symbol
from a module pulls that whole module's code into the object. To recover the
difference, every build compiles with `-ffunction-sections -fdata-sections` and
links with `-Wl,--gc-sections`, so any function or datum left unreferenced in the
final program is dropped at link time — vtable data sections keep every
dynamically-dispatched method reachable, so overrides are never wrongly removed.
The effect is large: a program that imports only `lineChart` from the ~2000-line
charting library links at **64 KB** instead of 325 KB, and an app that uses all
15 chart kinds at 317 KB instead of 715 KB. An unused import therefore costs
essentially nothing in the shipped binary. (The `tcc` fast-debug compiler
supports neither flag, so they are skipped there; release builds use `cc`/`gcc`
and get them.)

Cross-compile the same way with `--target` (see below):

```sh
./vytoc build app.vt --release --target linux-arm64 -o app-arm64

# Android: a shared library the JNI layer loads, built with the NDK's clang
NDK=$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin
./vytoc build app.vt --target android-arm64 --shared \
    --cc "$NDK/aarch64-linux-android24-clang"
```

Apps that use a **prebuilt native library** (e.g. `vyto/gfx`, which links
blend2d) ship the executable plus that library's `.so` next to it by default —
the shared lib is then amortized across apps on the device. For single-file
distribution, `--bundle` statically links every prebuilt native lib (and the
C++/GCC runtimes) into one executable, so there is no `.so` to ship alongside;
it then depends only on base system libraries (libc, libX11):

```sh
./vytoc build apps/uigfx/uigfx.vt --release --bundle -o app   # one file, no .so
```

## Why it's fast

- One pass per module: lex → parse → check → emit C. No IR.
- One `.c`/`.h` per module, content-hash cached — unchanged units are not
  re-emitted or recompiled (the Turbo Pascal unit model).
- Dev builds use `tcc` when installed, `cc -O0` otherwise; `--release` uses
  `cc -O2`. Typical rebuild on this repo's examples: ~50 ms with gcc.

## Highlights

- **Memory**: automatic ref counting, `weak` for back-references, `deinit`
  destructors that fire deterministically — widget trees tear down top-down.
  No GC, no pauses, and frees happen where you can see them.
- **Arenas**: `arena { }` is a lexical region where `new` bump-allocates and the
  whole block is released at once — no refcount traffic per object, no
  destructors to run. `new@name` targets an enclosing region by name. This is
  the answer for bulk and short-lived data (a parse tree, a frame's worth of
  geometry), where per-object counting is the cost that matters.
- **Classes**: single inheritance, `virtual`/`override`, `new`, `super.init`
  and `super.method()` so an override can extend rather than copy, `builder fn`
  methods that return the receiver's own type for chaining, and `deinit`.
- **Generics**: generic functions, structs and classes, monomorphized at the
  call site — `Stack<T>`, `Map<string, T>`, a generic widget. No boxing and no
  runtime type tags; each instantiation compiles to its own concrete C.
- **Closures**: `(x) => expr`, typed `fn(T): U`, captures by value. A method
  bound to its receiver (`obj.method`) and a generic function are both usable as
  plain function values.
- **Reactivity**: `vyto/reactive` gives fine-grained signals, computeds and
  effects with automatic dependency tracking — reading a signal inside a
  computed subscribes to it, so a change recomputes only what it actually
  reaches. `Window.watch` binds that to widgets, and the domain is disposed with
  the window, so a capture never leaks.
- **FFI**: `extern "C"` blocks, exact-layout structs, `#link "lib"`.
- **Native packages**: a module directory with `native/src/*.c` (compiled
  and linked automatically) or prebuilt `native/<platform>/*.so` (linked
  with an `$ORIGIN` rpath and shipped next to the executable).
- **vytobind**: generates the `extern` binding from a C header —
  `vytobind zlib.h --lib z --filter 'compress*' > zlib.vt`.
- **vytopack**: fetches a third-party package into `vyto_modules/` and pins it
  in `vyto.lock` — `vytopack install --url=<git url> --rev=v0.3.1`. Imports
  then resolve with no flag. Fetching shells out to `git`; see
  `src/vytopack/README.md`.
- **Module search path**: an import resolves against the importing file's own
  directory, then any package root (`--modpath`, `$VYTO_PATH`, a
  `vyto_modules/` found by walking up), then the stdlib. A file under a root is
  named by its root-relative path, so two packages may each ship a `config.vt`.
- **C callbacks**: `cthunk(closure)` turns a Vyto closure into a C function
  pointer (userdata-first or `cthunk_last` for userdata-last APIs).
- **Cross-compilation**: `vytoc build app.vt --target linux-arm64` (also
  `windows-x64`, `android-arm64`, macOS triples — a non-host triple needs its
  own toolchain via `--cc`)
  (`--cc`/`VYTO_CC` for custom toolchains, e.g. `zig cc`).
- **Asset bundling**: `--with-assets` embeds an app's `assets/`, `conf/` and
  `storage/` directories into the binary as an in-memory VFS, and `vyto/asset`
  reads through the same call either way — so a GUI app with fonts and images
  ships as a single file, and the development build still reads them off disk.
- **Freestanding**: `--freestanding` builds with **zero libc** behind six
  `vt_host_*` hooks (alloc/realloc/free/write/write_err/abort) and emits a
  linkable `.a` — the whole platform seam for bare metal, exercised in the test
  suite.
- **Safety**: bounds-checked arrays, checked downcasts, `panic` with
  file:line.

See `examples/` (`01_hello` … `99_super_method`) for a tour of the language
and stdlib.

## In four snippets

### Canvas drawing — `vyto/gfx`

A 2D canvas over blend2d: gradients, shapes, vector paths, text. From
[apps/gfxdemo](apps/gfxdemo/gfxdemo.vt) (trimmed).

```js
import { Surface, Rect } from "vyto/surface";
import { Canvas } from "vyto/gfx";
import { Path } from "vyto/geom/path";

fn main() {
    let w = 480;
    let h = 320;
    let s = new Surface("canvas demo", w, h);
    let cv = new Canvas(w, h);
    cv.loadFont("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", 15.0);

    // background gradient
    cv.linearGradientRect(0.0, 0.0, w as float, h as float,
                          0.0, 0.0, 0.0, h as float, 0x141821, 0x20242E);

    // filled + stroked shapes
    cv.fillRoundRect(24.0, 24.0, 140.0, 90.0, 12.0, 0x3C5AC8);
    cv.strokeCircle(280.0, 70.0, 40.0, 3.0, 0xE0605C);

    // a radial-gradient orb
    let cols: i32[] = [0xFFDD66, 0x20242E];
    let pos: float[] = [0.0, 1.0];
    cv.radialGradientRectN(360.0, 24.0, 90.0, 90.0, 405.0, 69.0, 45.0, cols, pos);

    // a filled vector path (heart)
    let p = new Path();
    p.moveTo(120.0, 200.0);
    p.cubicTo(120.0, 175.0, 60.0, 168.0, 60.0, 200.0);
    p.cubicTo(60.0, 230.0, 100.0, 245.0, 120.0, 265.0);
    p.cubicTo(140.0, 245.0, 180.0, 230.0, 180.0, 200.0);
    p.cubicTo(180.0, 168.0, 120.0, 175.0, 120.0, 200.0);
    p.close();
    cv.fillPath(p, 0x3CA0E0);
    cv.strokePath(p, 3.0, 0xFFFFFF);

    cv.text(24.0, 150.0, "vyto/gfx canvas", 0xECECEC);
    cv.flush();

    s.blitPtr(cv.pixels(), w, h, Rect(0, 0, w, h));
    s.present();
    print("painted " + w + "x" + h + " canvas, stride=" + cv.stride());
}
```

### Widgets — `vyto/ui`

The whole widget set in one screen: layout containers, a text field, a
checkbox, a live-updating list. From [apps/uidemo](apps/uidemo/uidemo.vt).

```js
import { Window, Column, Row, Label, Button, TextField, Checkbox, ListBox } from "vyto/ui";

class Demo {
    list: ListBox;
    status: Label;
    items: string[];
    checked: bool[];

    fn init() {
        this.list = new ListBox();
        this.status = new Label("0 items");
        this.items = [];
        this.checked = [];
    }

    fn add(text: string) {
        this.items.push(text);
        this.checked.push(false);
        this.refresh();
    }

    fn toggle(i: int) {
        this.checked[i] = !this.checked[i];
        this.refresh();
    }

    fn refresh() {
        this.list.set_items(this.items, this.checked);
        this.status.text = this.items.len + " items";
    }
}

fn main() {
    let win = new Window("UIDemo", 420, 480);
    let demo = new Demo();
    let input = new TextField("type and press Enter");
    let add = new Button("Add");
    let dark = new Checkbox("extra padding");
    input.grow = 1;
    demo.list.grow = 1;

    input.onSubmit = (t) => demo.add(t);
    add.onClick = (b) => demo.add("clicked!");
    dark.onToggle = (v) => demo.status.text = "padding=" + v;
    demo.list.onToggle = (i) => demo.toggle(i);

    win.root = new Column([
        new Label("vyto/ui demo"),
        new Row([input, add]),
        dark,
        demo.list,
        demo.status,
    ]);
    win.run();
    print("demo closed cleanly");
}
```

### Charts — `vyto/ui/chart`

A charting library built purely on the `vyto/ui` Painter vocabulary — no new
drawing primitives. One-liner factories mirror the widget ergonomics; fluent
setters tune the rest. A shared `ChartBase` gives every chart nice-number axes,
grid, legend, hover tooltips, and a draw-in animation, so each kind is only its
own geometry. Fifteen kinds ship — line/area/bar/pie, plus radar, candlestick,
box plot, heatmap, a log-scale axis, and more — each rich-first (blend2d AA) and
auto-degrading on the lean X11 tier.

```js
import { Window, Grid, series, ohlc,
         lineChart, barChart, pieChart, radarChartN, candlestick } from "vyto/ui";

// A smooth line, from bare y-values.
let line = lineChart([1.0, 4.0, 2.0, 8.0, 5.0])
    .title("Sales")
    .smooth(true);

// Grouped bars over labelled categories.
let bars = barChart(["Q1", "Q2", "Q3"], [
    series("Web", [20.0, 34.0, 28.0]),
]).title("Signups");

// A donut with outside slice labels + leader lines.
let pie = pieChart(["Rent", "Food", "Fun"], [1200.0, 650.0, 420.0])
    .title("Budget")
    .donut(0.55)
    .sliceLabels(true);

// A multi-axis radar (spider) chart.
let radar = radarChartN(["Spd", "Pow", "Def", "HP", "Mag"], [
    series("Knight", [6.0, 9.0, 4.0, 8.0, 2.0]),
]).title("Stats");

// Financial candlesticks: open / high / low / close per bar.
let candle = candlestick(["Mon", "Tue", "Wed"], [
    ohlc(30.0, 34.0, 28.0, 33.0),
    ohlc(33.0, 36.0, 32.0, 32.5),
    ohlc(32.5, 33.0, 27.0, 28.0),
]).title("Price");

let win = new Window("Charts", 1200, 520);
win.root = new Grid(3, 12, [line, bars, pie, radar, candle]);
win.run();
```

![vyto/ui charts](docs/images/charts.png)

The full 15-chart showcase is [apps/charts](apps/charts/charts.vt) — run it rich
(`./vytoc run apps/charts/charts.vt`) or lean (`… -- --surface`).

### Data grid — `vyto/ui/datatable`

A spreadsheet-grade table over a columnar `DataFrame` — one widget, built on the
same Painter vocabulary. Its powers: native multi-key **sort**, per-column
**filters** + global/scoped **search**, **group-by** with sticky footer
**aggregates**, **multi-select** with a checkbox gutter, inline **cell editing**,
drag-to-**resize**/**reorder** and **frozen** columns, zebra striping, per-column
formatters + heat-maps, row-detail panels, and **CSV/TSV export** — all
engine-side, so it stays snappy on frames with tens of thousands of rows.

```js
import { Window } from "vyto/ui";
import { DataTable } from "vyto/ui/datatable";
import { DataFrame, CK_AUTO, AGG_SUM } from "vyto/data/frame";

let df = new DataFrame(0);
let region  = df.addColumn("Region",  CK_AUTO);
let revenue = df.addColumn("Revenue", CK_AUTO);
// ... append rows ...

let dt = new DataTable(df);
dt.zebra = true;
dt.setFrozen(1);              // pin the first column while the rest scroll
dt.addAgg(revenue, AGG_SUM);  // sticky totals row
dt.showTotals(true);
dt.sortColumn(revenue, false); // sort by revenue, descending

let win = new Window("Sales", 1000, 560);
win.root = dt;
win.run();
```

![vyto/ui DataTable](docs/images/datatable.png)

The full showcase — sort/filter/search, group-by, a frozen ID column, currency
formatters + revenue heat-map, inline filter row, totals, cell editing, and CSV
export — is [apps/datagrid](apps/datagrid/datagrid.vt): run it rich
(`./vytoc run apps/datagrid/datagrid.vt`) or lean (`… -- --surface`).

### CLI + JSON — `vyto/net/http`, `vyto/util/json`

Fetch a JSON array from a REST endpoint and print it. From
[apps/posts](apps/posts/posts.vt).

```js
import { http_get } from "vyto/net/http";
import { json_parse } from "vyto/util/json";

fn main() {
    let url = "https://jsonplaceholder.typicode.com/posts";

    let limit = 10;
    let av = args();
    if (av.len > 0) {
        if (av[0] == "all") { limit = -1; } else { limit = av[0].to_int(); }
    }

    print("GET " + url);
    let resp = http_get(url).timeoutMs(10000).send();
    if (!resp.ok()) {
        print("request failed (status " + resp.status() + ")");
        return;
    }

    let posts = json_parse(resp.text());
    let total = posts.len();
    let show = total;
    if (limit >= 0 && limit < total) { show = limit; }
    print("fetched " + total + " posts, showing " + show);

    let i = 0;
    while (i < show) {
        let p = posts.at(i);
        let title = p.get("title").asString();
        print("#" + p.get("id").asInt() + " (user " + p.get("userId").asInt() + ")  " + title);
        i += 1;
    }
}
```

### Networking — `vyto/net/socket`

Vyto has no threads (§13) — but that doesn't mean one connection at a time.
Non-blocking sockets plus a `PollSet` event loop give real single-thread
concurrency, nginx-style: a slow client dribbling its request never blocks
anyone behind it. From [apps/httpd2](apps/httpd2.vt) (trimmed).

```js
import { socket_listen, Socket, PollSet,
         POLL_READ, POLL_WRITE, POLL_ERR } from "vyto/net/socket";
import { unixSec } from "vyto/util/time";
import { jobj, jint, jstr, json_encode } from "vyto/util/json";

class Conn { // READING until "\r\n\r\n" arrives, then WRITING until drained
    sock: Socket;
    inbuf: string;   // request bytes buffered so far
    out: byte[];     // full response, built once the request is complete
    off: int;        // how much of `out` has been sent already
    writing: bool;    // false = reading the request, true = sending the response
    fn init(sock: Socket) { 
      this.sock = sock; 
      this.inbuf = ""; 
      this.out = bytes(0); 
      this.off = 0; 
      this.writing = false; 
    }
    fn fd(): int {  // used as the connection's key in the `conns` map
      return this.sock.fd as int; 
    }
}

fn main() {
    let srv = socket_listen(8080);
    if (srv == null) { 
      print("cannot bind :8080"); 
      return; 
    }
    // non-blocking: accept()/recv()/send() return immediately instead of
    // blocking, so one thread can juggle many connections at once
    srv.setNonBlocking(true); 
    let srvFd = srv.fd as int;
    print("listening on http://127.0.0.1:8080");
    let ps = new PollSet();      // the poll set: one wait() covers every fd below
    ps.add(srv, POLL_READ);      // watch the listener for incoming connections
    let conns = new Map<string, Conn>(); // fd (as string) -> Conn
    while (true) {
        let n = ps.wait(-1);     // block until >=1 fd is ready; n = how many
        let i = 0;
        while (i < n) {
            let fd = ps.readyFd(i);
            if (fd == srvFd) { 
              acceptAll(srv, ps, conns); // listener ready: accept new connections
            }
            else if (conns.has(str(fd))) {
                let c = conns.get(str(fd));
                if ((ps.readyEvents(i) & POLL_ERR) != 0) { 
                  drop(ps, conns, c);       // connection errored or hung up
                }
                else if (c.writing) { 
                  onWritable(ps, conns, c); // mid-response: keep sending
                }
                else { 
                  onReadable(ps, conns, c); // still reading the request
                }
            }
            i += 1;
        }
    }
}

// Keep accepting until the backlog is drained — one POLL_READ event on the
// listener can mean several pending connections.
fn acceptAll(srv: Socket, ps: PollSet, conns: Map<string, Conn>) {
    while (true) {
        let s = srv.tryAccept();
        if (s == null) { break; } // would-block — accept backlog drained
        conns.set(str(s.fd as int), new Conn(s));
        ps.add(s, POLL_READ);     // new connection starts in READ mode
    }
}

// Fires when a connection has bytes to read. Accumulates into `inbuf` until
// the header block is complete, then hands off to route() and flips to WRITE.
fn onReadable(ps: PollSet, conns: Map<string, Conn>, c: Conn) {
    let rr = c.sock.tryRecv(4096);
    if (rr.wouldBlock()) { 
      return; // nothing to read yet — try again on the next event
    }
    if (rr.status <= 0) { 
      drop(ps, conns, c); 
      return; 
    } // EOF or error
    c.inbuf = c.inbuf + str(rr.data as cstring);
    if (c.inbuf.index_of("\r\n\r\n") < 0) { 
      return; 
    } // header incomplete
    c.out = route(c.inbuf); c.writing = true; // build the response, switch to WRITE
    ps.modify(c.sock, POLL_WRITE);            // wait for this socket to be writable
    onWritable(ps, conns, c); // try to send immediately
}

// Fires when a connection can accept more bytes. Resumes from `c.off`, so a
// response that doesn't fit the socket buffer in one write just continues
// here on the next POLL_WRITE event.
fn onWritable(ps: PollSet, conns: Map<string, Conn>, c: Conn) {
    while (c.off < c.out.len) {
        let sent = c.sock.trySend(c.out.slice(c.off, c.out.len));
        if (sent == -1) { 
          return; 
        } // would-block — resume on the next event
        if (sent < 0) { 
          drop(ps, conns, c); 
          return; 
        } // error
        c.off += sent;
    }
    drop(ps, conns, c); // fully sent — Connection: close
}

// Parse "METHOD /path HTTP/1.1" and dispatch — the only two routes are
// / (html) and /api/time (json); everything else is a 404.
fn route(req: string): byte[] {
    let path = req.slice(0, req.index_of("\r\n")).split(" ")[1];
    print(path);
    if (path == "/") {
        return resp(200, "text/html", "<h1>vyto httpd2</h1><a href=/api/time>/api/time</a>");
    } else if (path == "/api/time") {
        let o = jobj();
        o.set("service", jstr("vyto-httpd2"));
        o.set("unix", jint(unixSec() as int));
        return resp(200, "application/json", json_encode(o));
    }
    return resp(404, "text/plain", "404 not found: " + path + "\n");
}

// Assemble a complete HTTP/1.1 response (headers + body) as bytes.
fn resp(code: int, ctype: string, body: string): byte[] {
    let head = "HTTP/1.1 " + code + " OK\r\nContent-Type: " + ctype
             + "\r\nContent-Length: " + body.len + "\r\nConnection: close\r\n\r\n";
    return strBytes(head + body);
}
// Connection finished (fully sent) or failed: unregister and forget it.
fn drop(ps: PollSet, conns: Map<string, Conn>, c: Conn) {
    ps.remove(c.sock); c.sock.close(); conns.remove(str(c.fd()));
}
// string -> byte[] — Socket.trySend only accepts raw bytes.
fn strBytes(s: string): byte[] {
    let b = bytes(s.len);
    let i = 0;
    while (i < s.len) { b[i] = s[i] as byte; i += 1; }
    return b;
}
```

## Standard library

Bundled under `lib/vyto/`, imported as `vyto/<path>`. Modules marked ⚙ are
backed by a native shim (compiled from source or a `#link`ed system library);
everything else is pure Vyto.

> Text handling spans the built-in `string` methods, `vyto/util/text`,
> `vyto/regex` and `vyto/intl/unicode`.
> **[docs/strings.md](docs/strings.md)** covers all four in one place, including
> the byte-vs-character rules that catch people out.

**Core & utilities**

| Module | What it gives you |
|--------|-------------------|
| `vyto/util/fmt` ⚙ | printf-style formatting (`fmt`, `fixed`, `hex`, `commas`, …) |
| `vyto/util/json` | JSON parse/encode (`JsonValue`, `json_parse`, `json_encode`) |
| `vyto/util/date` ⚙ · `vyto/util/time` ⚙ | calendar dates (strftime/strptime) · clocks, durations, timers |
| `vyto/math` ⚙ | libm math (`sin`, `sqrt`, `pow`, …) |
| `vyto/io/file` ⚙ | files & paths (`File`, read/write, `file_exists`, `mkdirs`, …) |
| `vyto/os` ⚙ | environment, args, process helpers |
| `vyto/cli` | flags, options, operands and subcommands, generated `--help`, and non-panicking `parse_int`/`parse_float`/`parse_bool` |
| `vyto/util/log` | levelled, structured logging with a JSON-lines sink |
| `vyto/regex` ⚙ | Perl-compatible regular expressions (PCRE2, vendored and JIT-compiled) — `Regex`, named groups, `findAll`, `replaceAll`, `split` |
| `vyto/validator` | validation for input and literals — a check chain where coercion changes its type (`.asInt().between(1, 65535)`), one error per failing value, character-aware length rules |
| `vyto/util/uuid` ⚙ | UUID v4 and v7, plus the CSPRNG they need (`rand_bytes`, `rand_int`) |
| `vyto/os/worker` ⚙ | `fork()`-based `WorkerPool` — CPU parallelism, no shared state |
| `vyto/coll` | containers: `Deque`, `RingBuffer`, `Heap`, `HashMap`/`HashSet` (any key type), `BitSet`, `LRU`, and `Slab` — an index-based arena whose handles are ints, so a graph of them cannot form a reference cycle |
| `vyto/ds` | index structures: `Trie`, `Dsu` (union-find), `Fenwick`, `SegTree`, `Bloom`, `SkipList`/`SkipMap` (ordered set and map, with `ceiling`/`floor`), `Graph` (BFS/DFS/topo/Dijkstra), `IntervalTree` — all flat-array backed, no node objects |
| `vyto/mmap` | memory-mapped files as zero-copy `byte[]` views — read a 40 GB file without loading it. Read-only, read/write, windowed and anonymous mappings; the view retains its `Mapping`, so the pages cannot be unmapped while it is alive |
| `vyto/hash` | non-cryptographic hashing: FNV-1a, xxHash64, SipHash-2-4, CRC-32/32C, plus the `hash_str`/`hash_int` helpers a table wants |

**Data formats** — all pure Vyto, all soft-failing (a parse error is a value, never a panic)

| Module | What it gives you |
|--------|-------------------|
| `vyto/util/csv` | RFC 4180 reader/writer, dialects, sniffing, streaming |
| `vyto/util/xml` | pull parser + small DOM, namespaces, entities |
| `vyto/util/toml` · `vyto/util/ini` | configuration formats, parsed into a `JsonValue` |
| `vyto/util/markdown` | CommonMark blocks and inline spans, to a tree and to HTML |
| `vyto/util/html` | HTML escaping and generation (`html_escape`, `HtmlBuilder`) |
| `vyto/util/url` | URL parse/join/format, query strings, percent-encoding |
| `vyto/util/mime` | media types, base64, quoted-printable, multipart |

**Data & persistence**

| Module | What it gives you |
|--------|-------------------|
| `vyto/db` | SQL without writing SQL: `select`/`insert`/`update`/`deleteFrom` and a `table(...)` schema builder, both rendered per dialect. `Db`, `Result`, `Cursor` and a `Tx` that rolls back in `deinit` if you return without committing. Values are always bound, never interpolated. Reads a schema back out too — `db.describe("users")` gives you columns, keys, indexes and foreign keys |
| `vyto/db/sqlite` ⚙ | the SQLite driver — **the amalgamation is vendored**, so it builds on a fresh clone with no `-dev` package. A `Row` copies its cells, so it outlives the statement, the connection, and the `Db`. `apps/db_test` loads a hundred million rows through it and serves them |
| `vyto/db/pgsql` | the PostgreSQL driver — **pure Vyto**, speaking the v3 wire protocol over a socket. No libpq and no GPL question. SCRAM-SHA-256 and md5 authentication, per-column binary results so a `float8` is exact, and schema introspection over `pg_catalog`. TLS through `vyto/crypto/openssl` with the full libpq `sslmode` ladder, so managed providers work — which is the one thing that has to be installed, `libssl-dev`. `examples/105_pgwire.vt` asserts all of it — 335 assertions — against a recorded transcript, with no PostgreSQL installed |
| `vyto/db/mysql` | the MySQL / MariaDB driver — **pure Vyto**, speaking the client-server protocol over a socket. No libmysqlclient, so no GPL/LGPL question about the shipped binary and nothing to provision. Prepared statements over the binary protocol (never client-side escaping), `mysql_native_password` and `caching_sha2_password` — including the full exchange MySQL 8 demands on a cache miss, which works because the driver has TLS — real `lastInsertId`, introspection over `information_schema`. `examples/106_mywire.vt` asserts it — 210 assertions — with no MySQL installed |
| `vyto/data/frame` ⚙ | a native columnar `DataFrame` for Excel-scale data — millions of rows with sort, filter, group-by and join that stay sub-second, strings interned into a shared arena |

**Internationalization** — `vyto/intl` ⚙ (ICU-backed)

| Module | What it gives you |
|--------|-------------------|
| `vyto/intl` | `Locale`, locale detection, shared enums |
| `vyto/intl/unicode` | codepoints, NFC/NFD normalization, locale case, grapheme/word/line segmentation, collation |
| `vyto/intl/number` | locale number / currency / percent formatting |
| `vyto/intl/datefmt` | locale date/time formatting |
| `vyto/intl/message` | ICU-MessageFormat subset + CLDR plurals + JSON catalogs |

**Networking** — `vyto/net` ⚙

Benchmarked in the public [$12 server challenge](https://github.com/arjaythedev/twelve-dollar-server-challenge/blob/main/LEADERBOARD.md)
(one shared 1 vCPU / 2 GB box, the same load test for every entry, SQLite as the database):
[on `vyto/net/server`](https://github.com/arjaythedev/twelve-dollar-server-challenge/tree/main/submissions/vyto-epoll-emuthomi)
it held 105,000 users at 10,306 req/s, and
[on `vyto/net/uring`](https://github.com/arjaythedev/twelve-dollar-server-challenge/tree/main/submissions/vyto-iouring-emuthomi)
172,000 users at 16,882 req/s (December 2026).

| Module | What it gives you |
|--------|-------------------|
| `vyto/net/http` ⚙ | HTTP client, `HttpPool` fan-out (libcurl multi) |
| `vyto/net/server` | HTTP/1.1 server — routes with `:params`, one reactor (`runSingle`) or pre-forked over `SO_REUSEPORT` with a supervisor (`run`). Pure Vyto over `vyto/net/socket`; `apps/hackernews` is built on it |
| `vyto/net/socket` ⚙ | TCP/UDP sockets, non-blocking mode, `PollSet` event loop |
| `vyto/net/uring` ⚙ | Linux io_uring for servers that drive their own sockets: direct descriptors (no fd per connection), multishot receive into provided buffers, batched submit and reap. Raw syscalls, no liburing |
| `vyto/net/websocket` ⚙ | WebSocket client |
| `vyto/net/link` · `vyto/net/wifi` ⚙ | interface status and the control plane · WiFi scan and connect |
| `vyto/net/ifaces` ⚙ | every adapter's kind (Ethernet, Wi-Fi, mobile), state, IPv4 address and subnet — Linux, macOS, Windows |
| `vyto/net/raw` ⚙ | link-layer Ethernet frames over `AF_PACKET` |

**Graphics & UI**

| Module | What it gives you |
|--------|-------------------|
| `vyto/surface` ⚙ | windowing + event loop (X11 / Win32 / framebuffer / headless) |
| `vyto/gfx` ⚙ | 2D canvas (blend2d): shapes, gradients, text, images |
| `vyto/ui` | widget toolkit — layout, widgets, dialogs, nav, skins (iOS/macOS/Material) |
| `vyto/mobile/android/ui` | the Android tier of the toolkit: `AndroidWidget` (taps on release, long-press to context or text selection, 48dp targets, ripple), `Scaffold`, `TopBar`, bottom nav, bottom sheet, drawer (either edge), FAB and speed dial, date/time pickers, pull-to-refresh, and `SafeArea` for the system bars |
| `vyto/mobile/android` ⚙ | the platform behind it — a `Canvas` painter, storage, the soft keyboard, camera preview, sensors, location, notifications, haptics, share/deep-link intents, and a `Manifest` that generates `AndroidManifest.xml` from the capabilities the app declares |
| `vyto/anim` · `vyto/geom` | animation/easing · vectors, `Mat4` transforms & vector paths |
| `vyto/geo` | geodesy — coordinates, datums, ECEF/ENU, projections, tiles, GeoJSON |

**Hardware** — `vyto/hw` (Linux device interfaces; see
[docs/hardware.md](docs/hardware.md))

Every one of these is a file descriptor, a sysfs read or an ioctl — so they are
thin shims over what the kernel already exposes, and they poll alongside sockets
in the same event loop rather than needing a thread each.

| Module | What it gives you |
|--------|-------------------|
| `vyto/hw/serial` ⚙ | serial / TTY ports as poll-able fds |
| `vyto/hw/usb` ⚙ | USB device enumeration and control/bulk transfers |
| `vyto/hw/input` ⚙ | keyboards, mice, gamepads and touch over `/dev/input` |
| `vyto/hw/gpio` ⚙ | GPIO lines over the gpiochip character device (v2 uAPI) |
| `vyto/hw/i2c` ⚙ · `vyto/hw/spi` ⚙ | I2C and SPI bus masters — register reads, full-duplex transfers |
| `vyto/hw/sensors` | IIO sensors (accelerometer, gyro, magnetometer, light, temperature) via sysfs |
| `vyto/hw/power` | battery, AC adapter and thermal zones — capacity, charge state, temperatures |
| `vyto/hw/device` ⚙ | generic character-device byte I/O, for anything without its own module |
| `vyto/hw/ioctl` ⚙ | the ioctl escape hatch, when a driver has no nicer interface |
| `vyto/hw/uevent` | kernel device events — the push source hotplug needs |
| `vyto/hw/camera` ⚙ | webcam capture over V4L2 |
| `vyto/hw/location` | GPS: gpsd over a socket, or NMEA parsed from a serial stream — no shim at all |
| `vyto/hw/sdr` ⚙ | software-defined radio capture |

Some packages need a one-time native setup — see [Native dependencies](#native-dependencies).

## Layout

```
src/       compiler (C99): lexer, recursive-descent parser, checker, C emitter
runtime/   vyto_rt.{c,h}: RC objects, strings, arrays, maps, closures
lib/vyto/  bundled stdlib modules (see "Standard library" above)
examples/  01_hello … 99_super_method + golden .expected outputs
```

## Native dependencies

The compiler itself (`make`) needs only a C99 toolchain — zero third-party
deps. Some stdlib packages bind native libraries and need a one-time setup
before use (a bare clone builds `vytoc` and runs the core/stdlib examples
without them):

- **`vyto/gfx`** (blend2d) — run `lib/vyto/gfx/native/build-blend2d.sh`
  (needs cmake + ninja + a C++ compiler). Not vendored in git.
- **`vyto/intl`** (ICU) — links the system ICU by default; install
  `libicu-dev` (Debian/Ubuntu) or `libicu-devel` (Fedora). For `--bundle` or
  targets without a system ICU, run `lib/vyto/intl/native/build-icu.sh`.
- **`vyto/regex`** (PCRE2) — **nothing to do.** PCRE2 and sljit are vendored
  under `lib/vyto/regex/native/src/pcre2/` and compiled from source on every
  build, so the module works on a bare clone and on every target, Windows
  included. This is the one deliberate exception to "fetch, don't vendor";
  `lib/vyto/regex/README.md` explains why and what it costs.

## Platform status

Vyto compiles to C99 against an ~1.9K-line runtime with no dependencies
beyond `malloc`/`stdio`/`string.h`, so the language itself is portable
anywhere a C compiler is. Status below is about the *surface* (windowing)
backend and stdlib native shims, which vary per target.

| Platform | Status | Notes |
|----------|--------|-------|
| **Linux** (x86_64, arm64) | ✅ Fully supported | Primary dev + CI platform. X11 GUI backend, full stdlib, `make test` runs here. |
| **Embedded / bare-metal** | ✅ Core supported | `--freestanding` builds the compiler and runtime with zero libc — six `vt_host_*` hooks (alloc/realloc/free/write/write_err/abort) are the entire platform seam, output is a linkable `.a`. Verified in the test suite. No display driver ships in-tree; that's embedder-supplied, as with any bare-metal C project. |
| **Windows** (x86_64) | ✅ Supported | `--target windows-x64` cross-compiles with mingw-w64 (picked automatically), LLP64 mapping (`clong`/`culong`) done. Win32 GDI surface backend in `vsurf.c` (WndProc → event queue), **verified on real Windows 7 hardware**: a `vyto/surface` app, a `vyto/ui` + `GfxPainter` app and a raw-`Canvas` app all render — which also proves `__attribute__((constructor))` fires on PE, so the `--with-assets` VFS registry populates and bundled fonts resolve. Six shims carry `_WIN32` branches: `time` (kernel32, since mingw *declares* `clock_gettime` but it lives in libwinpthread), `date` (a hand-written `strptime` — Windows has none in any form), `os` (cmd.exe, not a POSIX shell), `file`, `net/socket` (Winsock), and `os/worker`. blend2d cross-builds too, so `vyto/gfx` works. **Not portable:** `vyto/hw/*` (Linux device interfaces) and `vyto/intl` (ICU). |
| **macOS** (x86_64, arm64) | 🚧 Partial, untested | Cross-compile triples exist but need your own `--cc` (no bundled cross toolchain from Linux). CLI/stdlib should build as-is (POSIX + C99). GUI currently falls through to the X11 backend (needs XQuartz) — no native Cocoa/Metal surface shim yet. |
| **Android** (arm64) | ✅ Supported | NDK integration is wired: `--target android-arm64 --shared --cc <ndk-clang>` produces a `.so` exporting `vyto_app_main`, and `--shared` adds `-Wl,--no-undefined` (so a missing shim fails at link, not at `System.loadLibrary`) and `-Wl,-z,max-page-size=16384` (Android 15's 16 KB-page devices will not load a 4 KB-aligned `.so` at all). Surface backend is a `SurfaceView` — `lockCanvas`/`unlockCanvasAndPost` on the Vyto thread, no compositor race. `vyto/mobile/android` supplies the JNI shims, `SafeArea` insets, and Android-native `net`/`intl` (the desktop `vyto/net` and `vyto/intl` do **not** compile for this triple — their shims include curl and ICU headers unconditionally). Verified rendering on a real device (Android 12, API 31, arm64-v8a); a signed apk builds with no Gradle. Touch works but is human-driven only — MIUI blocks `adb` event injection, so it is not in any automated test; the widget-level behaviour it drives *is* covered, headlessly, by `make test-mobile`. Build checks live in their own runner (`tests/run_tests_android.sh`, 10 checks incl. 75 diffed JNI descriptors), deliberately outside `make test` so CI never downloads an NDK. |
| **iOS** | 📋 Planned | No native surface shim or Xcode project. `apps/iphone` is a themed UI simulator running on the desktop backend, not an actual iOS build. |
| **WebAssembly** (browser) | 📋 Planned | No `wasm32` triple and no browser surface backend in-tree yet. A spike showed the path: `--freestanding` with `clang --target=wasm32` and `wasm-ld` (no Emscripten) ran `examples/01_hello.vt` in Chrome, and `apps/snake` ran unmodified, with its blocking `wait_timeout` loop in a Web Worker that sleeps in `Atomics.wait` until a key arrives. Still to do: the triple (vytoc archives with GNU `ar`, which cannot index wasm objects, so `llvm-ar`/`llvm-ranlib` are needed), a canvas `vyto/surface` backend and a browser painter for `vyto/ui`, and `VT_NO_LIBC` arms for the stdlib shims the spike stubbed (`io`, `os`, `util`). |

Legend: ✅ works today · 🚧 partially wired, unverified · 📋 not started.

**Testing a non-host target.** `make test` runs on Linux. The other targets have
their own runners, kept out of `make test` so CI needs no cross toolchain:

| Runner | What it does |
|---|---|
| `make test-win` | Cross-builds 54 executables plus their goldens and a `run.ps1` into `tests/tmp/win-x64/`. It **stages only — nothing Windows executes on the Linux box.** Copy the directory to a Windows machine, run `run.ps1`, copy `results.txt` back. Goldens resolve `<name>.expected.windows-x64` before `<name>.expected`. |
| `sh tests/run_tests_android.sh` | Builds the `.so` and the Java against a real NDK/SDK and checks both directions of the JNI boundary — every descriptor `javap`-diffed against the compiled Java, and `Native.java`'s `native` methods against the `.so`'s exports. Needs `$ANDROID_NDK_HOME` / `$ANDROID_SDK_HOME`. |

Two behavioural differences worth knowing before you port an app:

- **`os/worker` on Windows is a re-exec pool, not `fork()`.** Workers are the
  same executable relaunched with `VYTO_WORKER_*` in the environment, re-running
  `main` until they divert into serve mode. So **anything `main()` does before
  that point runs once per worker.** Call `workerEntry(job)` as the first
  statement of `main` and that point is the first line — which also lets the
  pool be built later, or a dead worker be replaced with `respawn()`.
- **`vyto/net` and `vyto/intl` do not compile for `android-arm64`** — their shims
  include curl and the ICU headers unconditionally. Android apps use
  `vyto/mobile/android/{net,intl}` instead, which is why nothing in the tree
  trips over it.

## License

MIT — see [LICENSE](LICENSE).
