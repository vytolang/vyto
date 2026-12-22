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
- **No stale builds:** every compiled object is keyed on the exact C and
  compile command it came from, so clearing caches never fixes anything. If a
  library fix "doesn't work", the import is resolving a different copy of that
  module — check `vyto_modules/`, `--modpath`/`$VYTO_PATH` and `$VYTO_HOME`.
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
4. **Reference cycles leak.** Nothing frees them, and nothing fails. Every
   back-reference (child to parent, part to owner, observer to subject) must be
   `weak`. A closure or bound method stored on an object it captures is also a
   cycle: null it in teardown. Reading a `weak` field gives an optional; see
   syntax.md. To find one, run a debug build with `VYTO_OBJSTATS=exit` (lists
   what is still alive when main returns), or compare `obj_live("Type")` from
   `vyto/dev/objstats` before and after. That counting is for testing only:
   ship a plain `--release` build, never one built with `--objstats`.
5. **`readfile`, `readlines` and `listdir` panic** on a path they cannot
   read (missing, a directory, no permission). For a path from outside use
   `file_read`, `file_lines` and `dir_list`: they return `null` instead,
   and the checker makes you test it. `listdir` keeps `..` in its sorted
   names; `dir_list` drops it. A write's `bool` must be used: test it, or
   write `let _ = writefile(...)` when losing the write is fine.
6. **`s.to_int()` and `s.to_float()` panic on bad input.** For user input use
   `s.to_int_or(d)` / `s.to_float_or(d)`, or check `s.is_int()` /
   `s.is_float()` first. They take no whitespace: `trim()` first.
7. **Strings are bytes.** `.len`, `char_at` and slicing count bytes, so
    `"héllo".len == 6`. There is no `<` on strings: use `a.compare(b)` (-1/0/1),
    `a.is_bytes_less_than(b)`, or `a.is_char_less_than(b)` to ignore case.
    `.len` is a field, never `.len()`.
8. **`m.get(k)` panics on a missing key.** Use `m.has(k)` or
    `m.get_or(k, d)`. `Map` keys are always `string`; for other key types use
    `vyto/coll/hashmap`.
9. **`monoMs()` counts from boot, not from process start.** Don't use 0 to mean
    "never ran", because on a freshly booted machine `now - 0` is small. Use
    `-1`.
10. **No implicit numeric conversions.** `int` to `float` needs `x as float`,
    `float` to `int` needs `x as int` (which truncates). Integer `/` truncates.
    Under `--release`, signed overflow is C undefined behaviour, not
    wrap-around.
11. **Bulk data does not get one object per element.** A million small objects
    means a million headers and refcounts. Use parallel typed arrays, one
    string buffer with (offset, len) pairs, or `vyto/data`. `readlines()` on a
    large file costs roughly 3x the memory of `readfile()` plus one scan.
12. **A looping UI `Tween` repaints every frame.** Never use one as a timer.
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
