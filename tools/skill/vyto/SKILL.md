---
name: vyto
description: Write, fix and build programs in Vyto (vytolang), the systems language that compiles to C99 through `vytoc`. Use whenever the task touches a `.vt` file, `vytoc`, `vytopack`, a `vyto.json`, a `vyto_modules/` directory or an import from `vyto/...` — including apps built on Vyto that live outside the compiler repo. Covers syntax, the standard library map, idioms to copy, and the traps that compile cleanly but behave wrongly.
---

# Writing Vyto

Vyto compiles to C99 through `vytoc`. There is no garbage collector: memory is
reference counted, and frees happen as soon as the last reference drops. A
mistake usually shows up as a compile error, a `panic` with file:line, or a leak
that no test catches. There are no exceptions to catch.

The syntax looks like TypeScript, but the language is not TypeScript. **Read
[syntax.md](syntax.md) before writing more than a few lines.** Guessing from
JS/TS habits is the main source of wasted builds.

## Files in this skill

| File | Read it when |
|---|---|
| [syntax.md](syntax.md) | before writing Vyto: types, classes, closures, generics, imports, control flow |
| [stdlib-map.md](stdlib-map.md) | before writing anything a library might already do, so you don't rewrite it |
| [idioms.md](idioms.md) | for a task with a known shape: CLI, file, JSON, SQLite, HTTP, server, UI window |
| [errors.md](errors.md) | when `vytoc` rejects code, or the C compile fails with a strange symbol name |

The full reference is in the compiler repo's `docs/` (`types.md`, `classes.md`,
`builtins.md`, `strings.md`, `memory.md`, `native-bindings.md`, `events.md`).
Each package in `lib/vyto/<pkg>/` has a header comment, and most have a
README. **Read the module source before guessing an API**: the exports are at
the top of each file, and `grep -n '^export' lib/vyto/<path>.vt` lists them.

## Workflow

```sh
vytoc run app.vt                      # compile + run (debug: bounds, overflow and null checks on)
vytoc build app.vt -o app             # native executable
vytoc build app.vt --release -o app   # cc -O2; the debug checks compile out
vytoc build app.vt --target windows-x64 -o app.exe   # cross-compile needs --target, not just --cc
```

- **Iterate on one file** with `vytoc run`. In the compiler repo, `make test`
  takes minutes, so run it at the end, not after each edit.
- **Stale builds:** after editing a *library* `.vt`, the `.vyto-cache/` next
  to the entry file can still hold the old code. If a fix "doesn't work", run
  `--clean`, or `make clean-cache` in the compiler repo, before you debug any
  further.
- **Finding packages:** an import is looked up in the importing file's own
  directory, then `--modpath` roots (or `$VYTO_PATH`), then a `vyto_modules/`
  found by walking up, then the stdlib. A root *contains* packages, so for a
  checkout at `/src/mylib` pass `--modpath /src`. **The directory name is the
  import prefix.** `vyto.json`'s `name` does not change resolution, so a
  repo cloned under a different name breaks every import.
- `print()` goes to stdout. `panic(msg)` exits with status 101. Use
  `exit(code)` from `vyto/os` for any other status.

## The traps

Each of these compiles and then does the wrong thing, or fails far from where
the cause is. Check new code against this list.

1. **Evaluation is left to right**: `f() + g()` and `h(f(), g())` call `f`
   first, as template holes do. This holds from vytoc of 2026-12-18; before it
   the C compiler chose (gcc went right to left). Code that reads state a call
   changes is still clearest with the call on its own line.
2. **Closures capture by value.** A closure can call methods on a captured
   object, but `count += 1` on a captured `int` does not change the outer
   variable. Keep changing state in a class instance (see idioms.md "UI").
3. **Closures don't nest.** Writing a closure inside a closure is a compile
   error. Build it outside, or use a named function or a bound method
   (`obj.method`).
4. **A named function can be passed as a closure in one module only.** If two
   modules each pass `twice` where a `fn(int): int` is expected, the C compile
   fails on `v_<mod>_twice__c`. Keep every such use in one module, or wrap it
   in a lambda.
5. **A local function silently beats an import of the same name.** Before
   adding `import { name }`, run `grep -n 'fn name('` on the module. Prefer
   specific export names over short generic ones.
6. **Reference cycles leak.** Nothing detects them. Every back-reference (child
   to parent, part to owner, observer to subject) must be `weak`. A closure or
   bound method stored on an object it captures is also a cycle: null it in
   teardown. Reading a `weak` field gives an optional; see syntax.md.
7. **Backtick templates are raw.** `` `a\r\n` `` contains a backslash, `r`,
   a backslash and `n`, not CR LF. Build wire formats (HTTP, SMTP, CSV) with
   `"..."` strings or `{"\r\n"}` in a hole.
8. **File reads panic. File writes return `false`.** `readfile`, `readlines`
   and `listdir` abort the process on a missing path or a directory. Guard
   paths that come from outside: `file_exists` (true for directories too),
   `isdir`, and for `listdir` **`dir_readable`**. `isdir` passes on `/root`
   and `listdir` still dies there. `listdir` returns names sorted, **with
   `..` included** (but not `.`), so skip it before recursing.
9. **`s.to_int()` and `s.to_float()` panic on bad input.** For user input use
   `parse_int(s, out)` from `vyto/util/parse` or `vyto/cli`.
10. **Strings are bytes.** `.len`, `char_at` and slicing count bytes, so
    `"héllo".len == 6`. There is no `<` on strings: use `a.compare(b)` (-1/0/1),
    `a.is_bytes_less_than(b)`, or `a.is_char_less_than(b)` to ignore case.
    `.len` is a field, never `.len()`.
11. **`m.get(k)` panics on a missing key.** Use `m.has(k)` or
    `m.get_or(k, d)`. `Map` keys are always `string`; for other key types use
    `vyto/coll/hashmap`.
12. **`monoMs()` counts from boot, not from process start.** Don't use 0 to mean
    "never ran", because on a freshly booted machine `now - 0` is small. Use
    `-1`.
13. **No implicit numeric conversions.** `int` to `float` needs `x as float`,
    `float` to `int` needs `x as int` (which truncates). Integer `/` truncates.
    Under `--release`, signed overflow is C undefined behaviour, not
    wrap-around.
14. **Bulk data does not get one object per element.** A million small objects
    means a million headers and refcounts. Use parallel typed arrays, one
    string buffer with (offset, len) pairs, or `vyto/data`. `readlines()` on a
    large file costs roughly 3x the memory of `readfile()` plus one scan.
15. **A looping UI `Tween` repaints every frame.** Never use one as a timer.
    In `vyto/ui`, changing a widget's field does not repaint it: call
    `w.invalidate()` or `win.redraw()`.

## Before you finish

- Did it build under both `vytoc run` and `--release`? Release removes checks
  that may have been hiding a bug.
- Does any new field that points "up" or "sideways" use `weak`?
- Does every path that comes from outside (flag, env var, config, user)
  reach file builtins only through a guard?
- Does any expression contain two calls with side effects?
- If you edited a library, did you clear the cache before calling it fixed?
