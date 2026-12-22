# Vyto

A systems language that compiles to C99. `vytoc` emits C and shells out to a
host C compiler; there is no VM, no GC (reference counting instead), and no
LLVM. Anywhere a C compiler exists, Vyto runs.

Source files are `.vt`. The runtime prefix is `vt_*`. The install root env var
is `VYTO_HOME`; `VYTO_PATH` (or `--modpath`) adds package roots to the import
search — see "Module resolution" below.

## Goal

The language is designed for aggressive memory safety, small efficient
binaries, low memory consumption, low latency and be as fast as C while making
the code stupidly easy to read and write.

Every piece of builtin library code must adhere to this goal.

## Build and test

```sh
make                  # builds vytoc + vytobind + vytopack + vytotest
make test             # the suite: examples, error goldens, UI, tests/suite/*.sh
make test-clang       # the host cases again, every one built by clang
make test-dev         # unit tests under tests/unit/ (vyto/dev/test)
make test-pack        # vytopack: install, manifest, audit, shell-injection
make test-charts      # just the lib/vyto/ui/chart.vt cases (also in make test)
make test-mobile      # just the lib/vyto/mobile/android/ui.vt cases (also in make test)
make test-win         # cross-build the windows-x64 slice into tests/tmp/win-x64
make test-wine        # test-win, then run that slice under Wine (not Windows 7)
make test-desktop     # vyto/desktop vs the real zenity/kdialog on Xvfb (xdotool)
make clean-cache      # remove every .vyto-cache in the tree
```

**`make test` is not the whole suite.** These targets are split out of it, so a
green `make test` says nothing about what they cover — run the matching one
after touching its area, and all of them before a release:

| Target | Covers | Split out because |
|---|---|---|
| `test-pack` | 36 checks over `src/vytopack` — install, manifest parsing, `audit`, and the URL/rev/dir rejection cases | shells out to `git` repeatedly. No network: it clones a throwaway repo it creates under `tests/tmp` |
| `test-clang` | the ~375 host cases (examples, error goldens, UI, fixtures), each built with `VYTO_CC=clang` | a second compiler is a second full set of objects (~70 s cold); the topic files are left out because many pass their own `--cc`/`--target`, which `VYTO_CC` would override |
| `test-dev` | unit tests in `tests/unit/` written against `lib/vyto/dev/test` — assertions on values, not a stdout diff | the framework's own selftest is deliberately red, and four fixtures must be *reported* failing, so it needs its own verdict logic |
| `test-win` | the windows-x64 portable slice | only *stages* into `tests/tmp/win-x64`; runs nothing. Copy it to a Windows box to execute |
| `test-wine` | the same slice, run under Wine | Wine is not Windows 7: a fast first check, not the check of record. Prefix in `~/.cache/vyto/wineprefix` |
| `test-desktop` | `vyto/desktop` against the real zenity/kdialog, each dialog answered by xdotool on Xvfb | needs Xvfb + xdotool + a dialog program and takes ~40 s. `make test` covers the exact argv with a fake |
| `test-skill` | every complete program in the AI-agent skill, `tools/skill/vyto/` | builds 13 programs, including UI and network ones. Run it after changing the skill or any API it shows |

`test-pack`'s rejection cases are the ones worth knowing about: they assert the
refusal *reason*, not merely that the command failed, because fault injection
showed an exit-status-only check passed with validation stubbed out entirely.
Anything touching `safety.vt` needs this target, not `make test`.

### How the suite runs, and how a case is scored

`tests/run_tests.sh` writes a plan of ~360 cases and hands it to
**`src/vytotest.c`**, a small C runner it compiles into `tests/tmp` (so the
suite always runs the runner in the tree). `make` also builds it as
`./vytotest`, for other projects' suites: a Vyto app's `run_tests.sh` can write
its own plan and run it with the `vytotest` beside `vytoc`. All cases
share one pool: examples, error goldens, UI/snapshot goldens (charts and mobile
included), and one case per **`tests/suite/<topic>.sh`** file for everything
else. About 40 s warm at `-j 4`, which is the CPU floor: what is left is work,
not waiting.

```sh
sh tests/run_tests.sh --only 'regex*'   # matching cases, plus what they need
sh tests/run_tests.sh --list            # every case and its last time
sh tests/suite/regex.sh                 # one topic file, no runner at all
./vytoc run examples/42_whatever.vt     # one example
```

A **golden** case passes only if its output equals the golden **byte for byte**
(a missing final newline fails) and it exits 0. A crash is reported by signal
number, a hang by the timeout (`VYTO_TEST_TIMEOUT`, default 300 s). Error
goldens must exit exactly 1. A **topic file** prints its own `PASS`/`FAIL`
lines; it fails on a `FAIL` line, a non-zero exit, a timeout, or **printing no
verdict at all**, so a file that silently stops testing cannot pass. A failing
case keeps its output in `tests/tmp/got/` and its scratch in `tests/tmp/case/`.
`tests/suite/runner.sh` checks every one of these refusals by its *reason*; it
was fault-injected five ways.

**A topic file must not depend on another, or share a path with one.** They run
at the same time. Put scratch under `$CASE_TMP`, or a `tests/tmp` path no other
file uses, and never `rm -rf` a directory other cases build in (delete
`tests/fixtures/.vyto-cache/<entry>`, not the whole cache). A case that needs
another's output says so with `needs=` in the plan (`09_prebuilt_so` needs
`greeter`). Each case runs in its own process group, and what it leaves running
is killed when it ends.

The runner schedules by the last run's timings (`tests/tmp/.vytotest-times`):
longest first, and a case occupies its **CPU share** of a slot, so a case that
spends 20 s on a server's timeout does not hold a slot real work could use.

**A test must never write under `src/`, `lib/` or `runtime/`, or to `vytoc`.**
`suite_left_sources_alone`, the last check, fails if it happens: a rewrite with
identical bytes still moves an mtime. (One did for months, and while a cache
guard keyed on lib/ mtimes existed, every run started cold.) Generate into
`tests/tmp`.

### Objects cannot be stale, so do not clear caches to "fix" a build

Every compiled object — runtime, package shims, and Vyto modules — lives in the
shared cache (`.vyto-cache/obj/`) under a key over exactly what the C compiler
reads: the source bytes, every `mod_*.h` it includes (transitively, found by
reading the emitted text), the runtime's digest, and the full compile command.
Module objects use a 128-bit key (`src/main.c`, "Vyto modules"). Identical
input means an identical object, so programs share them: a cold UI test is
~2 s and the next one ~0.5 s, where each used to compile the whole toolkit.

This replaced mtime rules that **did** serve stale objects (one-second mtimes,
interrupted builds, `--cc` not in the key), which is why older notes say to run
`make clean-cache` before regenerating goldens. That is no longer needed. If a
library edit seems to have no effect, the import is resolving another copy of
the module. Builds of one entry at the same moment are safe too: generated
files and the exe are written to a temporary and renamed, and a build compiles
its misses from a private copy of exactly the text it keyed
(`concurrent_builds_one_entry`, `object_key_not_poisoned`; the second caught a
debug build storing a `--release` build's object under its own key). Debug and
`--release` builds of one entry still link the same default exe path, so two
run *at the same instant* can run each other's. Three regression tests pin the key: `module_key_follows_headers`
(a header-only layout change must recompile the dependent),
`overflow_wrap_release` (`-fwrapv` must reach the module without `--clean`) and
`shim_restore_fallback` (with `VYTO_OBJ_CACHE=off`, a shim restored with its
old mtime must not stay stale; the fallback is keyed the same way now). All
three fail against the old code or a fault-injected key. Unused objects are
swept after 14 days (`VYTO_OBJ_CACHE_DAYS`). Not in the key: the identity of
the compiler binary behind `cc`.

## Layout

| Path | What |
|---|---|
| `src/` | the compiler: lex, parse, check, emit. `emit.c` writes C; `main.c` drives the toolchain |
| `runtime/` | ~1200 lines. Depends only on `malloc`, `stdio`, `dirent`, `stat` |
| `lib/vyto/` | the stdlib, one directory per package |
| `lib/vyto/ui` | the Vyto UI Toolkit |
| `examples/` | `NN_name.vt` + `NN_name.expected` — these *are* the test suite |
| `docs/` | user-facing docs |
| `local/docs/` | design docs, gitignored (see CLAUDE.local.md) |
| `vytobind` | C header → Vyto FFI binding generator |

## Module resolution

An import probes, in order: the **importing file's own directory** (not the
entry file's — this is what lets a package's internal imports work wherever the
package is dropped), then each registered **package root**, then
`$VYTO_HOME/lib` last so nothing shadows the stdlib. Roots come from `--modpath`
(repeatable), `$VYTO_PATH` (`:`-separated, ignored entirely if any `--modpath`
was passed), and a `vyto_modules/` found by walking up from the entry file.

**A root contains packages; it is not itself a package** — same shape as `lib/`
holding `vyto/`. For a checkout at `/src/vytoweb`, pass `--modpath /src`.

**A module name is global.** It prefixes every emitted C symbol (`v_<mod>_<n>`),
the header guard, and the flat cache filenames `mod_<mod>.c/.h/.o`, so two
modules sharing one is a fatal error, not a warning. A file **under a root** is
named by its root-relative path (`vyto_modules/vytoweb/router/router.vt` →
`vytoweb_router`, `lib/vyto/ui/ui.vt` → `vyto_ui`); a file under **no** root
keeps its bare stem. That is what lets two packages each ship a `config.vt`.

The duplicate-leaf collapse only fires when the leaf equals its parent
(`store/store.vt` → `..._store`), so `vyto-kv/src/store.vt` is
`vyto_kv_src_store`. Stripping a `src/` root is a manifest concept and is
deliberately not hardcoded — see `local/docs/PACKAGING.md` §3.2.

Roots are canonicalized and de-duplicated at registration. That is load-bearing,
not hygiene: `load_module` realpath's the module path before its prefix test, so
a non-canonical root silently falls through to bare-stem naming.

## Memory model

Reference counting, no GC, no tracing. Frees are deterministic — which is what
makes the low-latency and low-memory goals reachable — but **a strong reference
cycle leaks**. Nothing frees it and nothing fails.

**Seeing one:** debug builds (and `--release --objstats`) count objects per
type (`runtime/vyto_rt_objstats.c`). `VYTO_OBJSTATS=exit` lists what is still
alive after `main` returns, `kill -USR1 <pid>` prints the table, and
`vyto/dev/objstats` `obj_live("T")` lets a test assert a count; the `objstats`
check in `tests/run_tests.sh` pins all three build modes. **Testing only:** the
counting slows every allocation, so nothing that ships — apps, installers, the
release targets in tests — may be built with `--objstats`.

Break cycles with `weak`, a real keyword (`src/lex.c:9`). It compiles to
`vt_weak_set` on assignment and `vt_weak_drop` in the destructor
(`src/emit.c:1349`, `src/emit.c:1734`), so a weak slot reads as null once the
target is gone rather than dangling.

**Reading a `weak` field gives an optional, and the checker enforces it.**
`this.win.skin` is a compile error; test the path first (`if (this.win != null)`,
an early `if (this.win == null) { return; }`, a `&&` short-circuit, or bind a
local and check it). Writing to the path drops the narrowing. The rule exists
because a weak slot is *designed* to read null, so faulting on it is the wrong
failure mode — see `docs/memory.md` §3 and `tests/errors/weak_deref.vt`.

**Any back-reference — child to parent, part to owner — must be `weak`.** The
toolkit does this consistently and it is the pattern to copy:

```vyto
parent: weak Widget;        // ui/core.vt:1102
win: weak Window;           // ui/core.vt:1143
last_click_w: weak Widget;  // ui/core.vt:1868
```

Owning references (a parent's `children` array) stay strong. Getting this
backwards produces a leak that no test will catch, so it is worth checking
deliberately whenever a type gains a field pointing "up" or "sideways".

### Bulk data goes in an arena, not one allocation per element

The runtime pools small allocations by size class (`runtime/vyto_rt.c:26-53`),
so a single object is cheap. What is not cheap is *count*: a million-element
structure built one object per element pays a million headers, a million
refcount lifetimes, and scattered cache lines. That is the difference between
hitting the low-memory and low-latency goals and missing them.

**For lists, tables, and text at scale, allocate one contiguous backing buffer
and hand out offsets into it.** Elements become indices, not objects.

The reference implementation is `lib/vyto/data/native/src/coltable.c` — read it
before writing anything similar. Its shape:

- struct-of-arrays: each column is one typed buffer, so a cell is one indexed
  load with zero per-cell boxing
- strings are `(offset, len)` into a **shared string arena**, not a `string`
  per cell
- sort and filter never move column data; they permute an `idx` array that
  names the visible rows, so a 1M-row sort is a permutation of one `i64` array
- growth doubles, and `ct_reserve` pre-sizes so a bulk load is realloc-free

`StringBuilder` (`lib/vyto/util/text.vt`) is the same idea in the small: one
growing buffer instead of a fresh string per concatenation, and `clear()`
deliberately keeps the capacity so the buffer is reused across iterations
rather than reallocated.

Concrete trap: **`readlines()` allocates a string per line — mostly a memory
cost.** Measured on a 55 MB / 1M-line file (2026-11-10, after `readfile()`
learned to read a regular file once, straight into its result): **157 MB peak
RSS vs 56 MB** for `readfile()` plus one pass over the single buffer (2.8x), and
wall time 0.13-0.20 s vs 0.09-0.12 s on a loaded machine. The remaining time gap
is the page faults of touching ~96 MB of fresh pool memory for the line strings,
not per-line I/O: `vt_file_lines` reads the file once and `memchr`s through it.

So reach for `readfile()` when the file is large relative to available memory,
or when the read is on a hot path. For an ordinary config or log tool, a working
`readlines()` loop is fine — rewriting it costs readability for a few tens of ms.

This is a rule for bulk and unbounded data. Do not arena a handful of items —
it costs readability, and "stupidly easy to read" is in the goal too.

## Calling C (FFI)

Declare foreign functions in an `extern "C"` block, then `#link` what they need:

```vyto
#link "curl" if "linux"

extern "C" {
    fn gfx_fill_rect(c: rawptr, x: f64, y: f64, w: f64, h: f64, rgb: i32);
    fn vt_vfs_ptr(key: cstring): rawptr;
}
```

FFI parameter types are the C-shaped ones — `i32`, `i64`, `f64`, `cstring`,
`rawptr`, `clong`, `culong` — not Vyto's `int`/`float`/`string`.

**Conversions are explicit at every call site. This is not stylistic; the
checker requires it.**

| Direction | How |
|---|---|
| `int` → `i32` | `color as i32` — Vyto `int` is 64-bit, so this narrows |
| `float` → `f64` | nothing; already exact |
| `string` → `cstring` | `path.cstr()` |
| `cstring` → `string` | `str(p)` — a builtin, not an import |
| `T[]` → `rawptr` | `xs as rawptr`, **plus** `xs.len as i32` as a separate argument |

Arrays have no `.ptr()` method. Casting the array itself is the idiom:

```vyto
fn fillPolygon(xs: float[], ys: float[], rgb: int) {
    gfx_fill_polygon(this.handle, xs as rawptr, ys as rawptr,
                     xs.len as i32, rgb as i32);   // gfx/gfx.vt:156
}
```

A `float[]` reaches C as `double*`, since Vyto `float` is `f64`. A shim that
wants `float32` must narrow on the C side.

**A shim never says `long` where its extern says `i64`.** C `long` is 32-bit
on Windows (LLP64), so -1 arrives as 4294967295 and nothing on Linux can show
it — 153 bindings shipped that way. Use `int64_t`, or bind as `clong`.
`tests/ffi_width_check.py` (in `make test`) diffs every extern against its shim.

`vytobind` generates these blocks from a C header — `./vytobind foo.h --lib
name@platform --filter 'foo_*'` prints a `.vt` module on stdout. Checked-in
examples: `lib/vyto/surface/vsurf.vt`, `examples/greeter/greeter.vt`.

## Things that will bite you

**Evaluation is left to right, and vytoc has to enforce it.** C leaves the
order of `a() + b()` and `f(a(), b())` unspecified, and gcc (right to left)
and clang (left to right) really differ, so before 2026-12-18 the order
depended on the C compiler. Now `emit.c` (`bin_order_shows`, `args_list`,
`builtin_in_order`) stores the left operand / earlier arguments in temps
behind a comma operator whenever one side runs code and the other is not a
local or a literal; arithmetic on locals emits exactly as before. Builtins
(`s.slice(a(), b())`, `byte_comp(...)`) go through the same rule: each case
writes its own C call, so `builtin_in_order` hands it temps instead of the
argument expressions. A receiver is stored first only when it runs code
(`f().slice(...)`); a receiver that is a path (`this.items.push(g())`) is read
after the arguments, on purpose. Template holes and array literals were
already ordered the same way. `examples/123_eval_order.vt` checks it; run it
under `make test-clang` too, since `make test` is gcc only.

**`native/src/*.c` is globbed flat and every file compiles on every target.**
There is no per-file platform filter. A platform-specific source must wrap its
whole body in `#ifdef`, e.g. `lib/vyto/surface/native/src/vsurf_android.c`.
For a whole library that only one target needs, use **`native/<triple>/src/`**
instead: compiled for that triple only, keyed on its own tree (so a shim edit
does not rebuild it), with extra `-I` dirs from its `include-dirs.txt`.
`native/<triple>/stage/*` is copied beside the output. vyto/net's Windows curl
+ mbedTLS (~270 TUs) is the user; layout table in `docs/native-bindings.md`.
Shim objects compile `VYTO_JOBS` at a time (default: CPU count).

**A shim that reaches past the six `vt_host_*` hooks needs a `VT_NO_LIBC` arm.**
`--freestanding` splices `-ffreestanding -DVT_NO_LIBC -fno-builtin` into every
*package shim's* compile line, not just the runtime's (`src/main.c`), so an
unguarded `#include <sys/mman.h>` breaks the freestanding build of any program
that merely imports the package. The stub arm returns each entry point's
documented failure sentinel, which keeps the `.vt` free of platform
conditionals. First instance: `lib/vyto/mmap/native/src/mmap_shim.c`. Nothing
catches this by accident — the freestanding test builds `01_hello.vt`, which
imports nothing, so `tests/fixtures/mmap_freestanding.vt` exists to exercise it.

**`#link` conditions are OS-*prefix* matches on the target triple.**
`#link "X11" if "linux"` matches `linux-x64` and `linux-arm64` — and does *not*
match `android-arm64`. A non-matching condition silently drops the library;
nothing warns. Adding a triple means auditing all `#link` sites.

**`--release` signed overflow is C undefined behaviour, not wrapping.** The
debug check is dropped and the raw operator emitted; `-fwrapv` is opt-in, not
default (it can block loop optimisations): `--cc 'cc -fwrapv'`. The compile
command is part of every object's key, so no `--clean` is needed (it used to
be: the flag silently never reached user code). See `docs/types.md` "Integer
overflow".

**Cross-compiling needs a triple, not just `--cc`.** Objects are keyed on the
compile command, so `--cc` alone no longer reuses host objects, but the triple
still decides which `native/<triple>/` libraries, `#link` conditions and link
flags apply: `--cc <other-toolchain>` without `--target` gives a host-shaped
link. The known triples are a closed table in `src/main.c` (`cross_cc_table`).

**Generics are monomorphized**, non-generic base classes only, no bounds.

**Closures do not nest**, and a closure's parameters take no type annotations
(types come from the target). A callback built inside another closure is a
compile error: make it first, or keep it in a field, and pass it by name.

## Architectural seams worth not breaking

**`vyto/ui` must not depend on `vyto/gfx`.** The invariant is stated in
`lib/vyto/ui/core.vt` and currently holds — the only mentions of `vyto/gfx`
in `lib/vyto/ui` are comments.

**The rendering seam lives *below* the toolkit.** `Painter` and the lean-tier
`SurfacePainter` are in **`lib/vyto/surface/painter.vt`**, not `ui/core.vt`:
~45 virtuals where every rich operation degrades to a lean one on its own, and
none of them need a widget, a theme or a window. `vyto/ui/core.vt` imports the
three names (`Painter`, `SurfacePainter`, `WEIGHT`) and so re-exports them, so
`import { Painter } from "vyto/ui"` still resolves — a Vyto import *is* a
re-export, the same trick `vyto/net/http` uses for `url_encode`.

That placement is load-bearing, not tidiness: it is what lets `vyto/gfx`'s
`GfxPainter` compile with **zero `vyto/ui` modules**, and what makes an
ANSI-emitting terminal backend (MODULES.md Tier C) possible without the widget
tree. Adding a widget/theme dependency to `surface/painter.vt` would silently
re-couple all of it.

Renderers are swapped at runtime with `win.use_painter(p)`, and no library
constructs one — only app code does.

`Path` comes from `vyto/geom/path`, deliberately: it is the one structured type
in the `Painter` API and it must stay renderer-neutral.

**The Win32 window loop waits on sockets** (`vsurf.c` `vs_wait_timeout_fds`:
`WSAEventSelect` + `MsgWaitForMultipleObjectsEx`, ws2_32 looked up only if
already loaded). Never add `FD_CONNECT` to its mask: re-arming it on a
connected socket fires at once and the loop spun at ~85k wakeups/s. The idle
count is checked by `wine_channel_gui`.

**A second `Surface` on one loop must be registered with
`win.add_surface_source(s, drain)`.** On Win32 every window's messages come
through one thread queue, but `vs_wait` returns only for its own surface, so a
tap on a second window sat in that window's ring while the loop slept.
`add_surface_source` uses the X11 connection fd, or on Win32
`Surface.set_wakes_loop` (a 16-entry registry in `vsurf.c`; any registered
surface's queued events end the others' waits with `VS_EV_TIMER`). It is
opt-in because an undrained surface would end every wait and spin.
`wine_kiosk_tap_wakes` checks it. Its demo field has no caret blink, because
the blink's timer drains the queue anyway and hides a missed wake.

**`Window.repaint()` does partial *drawing*, not just partial presenting.**
`ui/core.vt:2111-2146` clips to the dirty rect and redraws only intersecting
widgets, assuming everything outside is still in the backbuffer. Any renderer
without a persistent backbuffer will produce garbage, not degraded output.

**A looping `Tween` repaints every frame.** Never use one as a passive timer,
and never re-arm one from `render()`.

## Native dependencies

blend2d (`vyto/gfx`) and ICU (`vyto/intl`) binaries are **not in git** — they
are built by `lib/vyto/*/native/build-*.sh`. On a fresh clone the gfx tests
silently skip rather than fail. `vyto/regex` (pcre2), `vyto/crypto/ecc`
(micro-ecc), `vyto/media/image` (stb_image_write + stb_image), `vyto/media/audio`
(miniaudio), `vyto/db/sqlite` (the amalgamation) and `vyto/compress` (zlib) *are* vendored and need nothing; each
carries a `native/refresh-*.sh --verify` that checks the committed tree against
its sha256 manifest. So is **vyto/net's windows-x64 curl + mbedTLS + Mozilla CA
bundle** (`lib/vyto/net/native/refresh-curl.sh`; Linux/macOS still link the
system libcurl). It replaced a UCRT-linked DLL that could not load on Windows
7; `curl_config.h` is generated by a real cmake configure in that script,
never hand-edited. mbedTLS 3.6 LTS ends March 2027 — plan the 4.x move. Only
**sqlite's, compress's, net's and audio's** are actually invoked by
`make test` — the other three are documented but manual, so a local edit inside
their vendored trees goes unnoticed until the next refresh silently reverts it.

That silent skip is exactly why those three are vendored — a must-have module
whose tests quietly do not run on a fresh clone is worse than one that is
missing. It is also why `vyto/media/image` keeps everything it does vendored:
encode, and since 2026-11 decode from memory (`decodeImageBytes`, stb_image,
needed on Windows where blend2d is not built). `vyto/media/image/decode` is the
separate blend2d route and stays opt-in because it reaches blend2d.

