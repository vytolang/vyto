# Compiler errors and what they mean

The messages below are what `vytoc` actually prints. They were captured by
compiling each mistake. Find the message, then apply the fix.

## Checker errors (`file.vt:line:col: error: ...`)

| Message | Cause | Fix |
|---|---|---|
| `'this.p' is a weak reference and may be null here` | reading a member through a `weak` field | `if (this.p != null) { ... }`, an early `if (this.p == null) { return; }`, or `let p = this.p;` then check `p` |
| `'this.c' is declared 'C?' and may be null here` | the same, for a `T?` field | the same fix. Writing to the path drops the narrowing, so check again after an assignment |
| `nested closures are not supported in v0.1` | a `=>` inside another `=>` | build the inner closure first, or use a named fn or bound method (`obj.method`) |
| `cannot infer closure type here; assign to a typed target` | `a.map((x) => ...)`, or a closure with no declared type | `let f: fn(int): int = (x) => x * 2;` then `a.map(f)` |
| `expected ')', got ':'` on a closure | type annotations on closure parameters: `(x: int) => ...` | drop them, because the types come from the target: `(x) => ...` |
| `arithmetic needs matching numeric types (float vs int)` | `x * n` with a float and an int | `x * (n as float)`, or `(x as int) * n`. Nothing converts implicitly |
| `type mismatch in let: expected float, got int` | `let y: float = n;` where `n` is an int variable | `n as float`. A bare literal (`let x: float = 3;`) is accepted |
| `type mismatch in argument: expected string, got int` | `print(genericFn(...))`; also any string parameter given an int | wrap it in `str(...)`, or use `+ ""` or a template |
| `strings have no '<': write …` | `a < b` (or `>`, `<=`, `>=`) on strings | what the message says: `a.is_bytes_less_than(b)`, `a.compare(b) <= 0`, or the `is_char_…` pair to ignore case |
| `cannot compare int and string` | `n == "1"` | convert one side: `str(n) == "1"`, or `s.to_int_or(d)` |
| `strings have no method 'len'` | `s.len()` | `.len` is a field: `s.len`. The same for arrays and maps |
| `strings have no method 'size'` (or any other name) | the method doesn't exist | see the method list in syntax.md or `docs/builtins.md` |
| `function 'f' must return a value on every path` | an `if` with no final `return` | add a trailing `return`. An exhaustive `switch` with returns in every arm also counts |
| `switch on enum 'E' does not handle E.B — add the arm(s), or a 'default'` | an enum switch that isn't exhaustive | add the arm, or `default: { }` |
| `type mismatch in let: expected int, got null` | `null` for a value type | value types can't be null. Use a sentinel such as `-1`, or a class/`T?` |
| `unknown class 'P'` on `new P(...)` | `P` is a `struct` | structs take no `new`: `P(1)` |
| `unknown name 'x'` / `unknown function 'f'` | a typo, or a missing import | add the import; `grep '^export' lib/vyto/<path>.vt` lists a module's names |
| `"m" has no 'x'` (maybe `— did you mean 'y'?`) | the import names something the module doesn't declare or re-export | fix the name; this is checked at the import, used or not |
| `'readfile' is a builtin and needs no import` | a builtin (`readfile`, `isdir`, `args`, `byte_comp`, ...) listed in an import | drop it from the list |
| `named arguments are not supported on builtin calls` | `print(s: "x")` | builtins are positional only |
| `cannot assign to constant 'K'` | assigning to a `const` | use `let`, or a field |
| `expected expression, got token` | `i++` | `i += 1`. There is no `++` or `--` |
| `expected ';', got token` | a `? :` ternary | use `if` / `else` with a `let` before it |
| `expected '{', got token` | `import * from ...` | only named imports: `import { a, b } from "m";` |
| `expected ';', got identifier` (pointing at the next line) | a missing `;` at the end of the line before | add it, because statements need `;` |
| `'f' is declared here and also imported from "m"` | the module defines a name it also imports | rename the local one, or drop it from the import. The local one used to win silently |
| `'f' is imported twice (from "a" and "b")` | two imports bring in different declarations under one name | drop one |
| `unknown escape '\d': write '\\d' ...` | a backslash in a `"..."` string **or a backtick template** that is not `\n \t \r \\ \" \0 \xHH` (or `` \` `` in a template) | double it, as the message says. Regexes and Windows paths in templates need this since 2026-12-18 |
| `writefile's result says whether the write happened` | `writefile(p, d);` (or `appendfile`) as a statement | `if (!writefile(p, d)) { ... }`, or `let _ = writefile(p, d);` when the write may fail harmlessly |
| `'x' is declared 'string?' and may be null here` after `file_read` | the checked readers return optionals | `if (t == null) { ... return; }` before using it |
| `cannot resolve import "x/y"; searched: ...` | the path isn't under any root | check the directory name (the import prefix *is* the directory name) and pass the **parent** of a checkout to `--modpath` |

## C compiler errors after a successful check

`vytoc` emits C into `.vyto-cache/<entry>/mod_<module>.c` and runs `cc`. When
the C fails, the Vyto source was accepted, so the cause is in code generation
or the build setup, not in your syntax.

| Symptom | Cause | Fix |
|---|---|---|
| a fix to a library `.vt` has no effect | the import resolves a different copy of the module (objects are keyed on exact input, so it is not the cache) | check `vyto_modules/`, `--modpath`/`$VYTO_PATH` and `$VYTO_HOME` |
| link errors after switching `--cc` to a cross compiler | the target triple, not `--cc`, picks `native/<triple>/` libraries, `#link` conditions and link flags | cross-compile with `--target <triple>` |
| `'long'` values wrong only on Windows | a shim declares `long` where the extern says `i64` | `int64_t` in C, or bind it as `clong` |
| a package's `.c` fails only on one target | every `native/src/*.c` compiles on every target | wrap the body in `#ifdef`, or move it to `native/<triple>/src/` |
| a `#link` library missing on one target | `#link ... if "linux"` is an OS-prefix match and doesn't match `android-*` | add a condition for that target |

## Runtime failures

A `panic` prints `file:line: panic: <message>` and exits with status **101**. In
debug builds, null dereferences, bounds checks and integer overflow panic. In
`--release` builds those checks are gone.

| Panic | Usual cause |
|---|---|
| `cannot open file` / `error reading file` / `cannot read a directory as a file` | `readfile`/`readlines` on a missing path, a directory or an unreadable file, so use `file_read`/`file_lines` and test for `null` (SKILL.md trap 5) |
| `cannot open directory` | `listdir` on a missing **or unreadable** directory, so use `dir_list` and test for `null` |
| index out of bounds | `xs[i]`, `first()`/`last()` on an empty array, `char_at`, `slice` |
| missing key | `m.get(k)`, so use `has` or `get_or` |
| `to_int` / `to_float` | input that isn't a number, so use `s.to_int_or(d)`, or check `s.is_int()` first |
| a failed downcast | `x as Sub` when `x` isn't a `Sub` |
| `Enum.parse` | an unknown name, so test `Enum.has(name)` first |
