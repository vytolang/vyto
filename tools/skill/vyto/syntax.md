# Vyto syntax, on one page

Each block that contains `fn main()` is compiled by `tools/skill/check.sh`, so
those blocks are known to build. Short fragments without `main` are not
compiled.

## Values, variables, control flow

```vyto
const LIMIT: int = 3;                  // top-level constants fold at compile time
const HALF: float = 1.0 / 2.0;

fn main() {
    let n = 7;                         // inferred int (64-bit)
    let x: float = 2.5;                // float is f64
    let ok: bool = n > 3 && x < 3.0;
    let name = "vyto";                 // string: immutable, refcounted, UTF-8 bytes
    n += 1;

    print(n / 2);                      // 4: int division truncates
    print((n as float) / 2.0);         // explicit cast, never implicit
    print("n=" + n + " ok=" + ok);     // + converts int, float, bool for you
    print(`{name} has {name.len} bytes`);   // template: one allocation, holes run left to right
    print(`tab\there, {{braces}}, a \` backtick`); // "..." escapes work in templates; {{ }} write a brace

    if (n > 5) { print("big"); } else if (n > 2) { print("mid"); } else { print("small"); }

    for (let i in 0..LIMIT) { print(i); }      // 0, 1, 2: the end is excluded
    let xs: int[] = [10, 20, 30];
    for (let v in xs) { if (v == 20) { continue; } print(v); }
    let i = 0;
    while (true) { i += 1; if (i >= 3) { break; } }

    switch (name) {                    // no fallthrough, no `break` needed
        case "vyto", "volt": { print("ours"); }
        default: { print("other"); }
    }
}
```

- Braces are required on every `if`, `for` and `while` body.
- There is no `++`, no ternary and no `===`. `==` compares strings by
  content.
- `break` inside a `switch` leaves the enclosing **loop**, not the switch.
- `str(x)` turns an `int`, `float`, `bool` or `cstring` into a string. `str`
  of a float uses `%g` at 6 digits, so avoid printing raw floats into golden
  files.

## Types

| Type | Notes |
|---|---|
| `int`, `float`, `bool`, `byte` | value types. `int` = `i64`, `float` = `f64`, `byte` = `u8` |
| `i32`, `i64`, `u8`, `f64`, `clong`, `cstring`, `rawptr` | FFI-shaped; needed at `extern "C"` boundaries |
| `string` | `.len` is a field and counts bytes |
| `T[]` | growable, refcounted array. Index out of bounds panics |
| `Map<string, V>` | `new Map<string, V>()`. Keys are always `string` |
| `struct` | value type, copied on assign/pass/return, cannot be null |
| `class` | reference type, refcounted, can be null |
| `enum` | a distinct int-backed type, `Color.Red`; `switch` on it must be exhaustive |
| `fn(A, B): R` | function value; `null` is allowed |
| `T?` | reference that may be null; the checker makes you test it before a dereference |

Array methods: `push pop first last nth is_empty contains index_of reverse
clear reserve insert remove_at extend concat slice fill join map filter each
find_index any all reduce sort`. Map methods: `set get has remove get_or keys
values is_empty clear merge`, plus `.len`. String methods: `contains
starts_with ends_with index_of last_index_of count char_at slice to_upper
to_lower trim trim_start trim_end repeat pad_start pad_end replace reverse
split lines to_int to_float is_int is_float to_int_or to_float_or is_empty
cstr compare`. The full list with signatures is in
`docs/builtins.md`.

## Structs, classes, enums

```vyto
struct Point {
    x: float;
    y: float;
    fn plus(o: Point): Point { return Point(this.x + o.x, this.y + o.y); }
}

enum Kind { Circle, Square }

class Shape {
    name: string;
    fn init(name: string) { this.name = name; }    // one init per class, no overloads
    virtual fn area(): float { return 0.0; }        // dispatch needs `virtual` ...
    deinit { }                                      // runs as soon as the last ref drops
}

class Circle extends Shape {
    r: float;
    const UNIT: float = 1.0;                        // class constant
    fn init(r: float) { super.init("circle"); this.r = r; }
    override fn area(): float { return 3.14159 * this.r * this.r; }   // ... and `override`
    static fn unit(): Circle { return new Circle(Circle.UNIT); }
}

class Node {
    label: string;
    parent: weak Node;                              // back-reference: ALWAYS weak
    kids: Node[];
    note: string?;                                  // may be null, and says so
    fn init(label: string) { this.label = label; this.kids = []; this.note = null; }
    builder fn add(k: Node) { k.parent = this; this.kids.push(k); return this; }
    fn parentLabel(): string {
        let p = this.parent;
        if (p == null) { return "(root)"; }         // reading a weak gives an optional
        return p.label;
    }
}

fn kindName(k: Kind): string {
    switch (k) {                                    // exhaustive: no default needed
        case Kind.Circle: { return "circle"; }
        case Kind.Square: { return "square"; }
    }
}

fn main() {
    let p = Point(1.0, 2.0).plus(Point(3.0, 4.0));  // structs: no `new`
    let shapes: Shape[] = [new Circle(1.0), Circle.unit()];
    let c = shapes[0] as Circle;                    // checked downcast: panics if wrong
    let root = new Node("root").add(new Node("a"));
    print(`{p.x} {c.area() > 3.0} {root.kids[0].parentLabel()} {kindName(Kind.Square)}`);
    print(Kind.Circle.name() + " " + Kind.parse("Square").name() + " " + Kind.has("Nope"));
}
```

- Fields with no `init` start at zero, `false` or `null`.
- Default and named arguments: `fn box(w: int, pad: int = 0)`, then call it as
  `box(3, pad: 2)`.
- There are no interfaces and no traits. Use a base class with `virtual`
  methods. Tagged classes with a `kind: int` field switched over are also
  common in the stdlib.
- Iteration by duck typing: any class with `fn len(): int` and
  `fn at(i: int): T` works in `for (let x in obj)`.
- A narrowing check (`if (x != null)`, an early `return`, `&&`, a bound local)
  is dropped when you write to that path. Bind a local if a call might clear
  the field.

## Functions, closures, generics

```vyto
fn apply(f: fn(int): int, x: int): int { return f(x); }
fn inc(x: int): int { return x + 1; }

fn maxOf<T>(a: T, b: T, gt: fn(T, T): bool): T {   // monomorphized, no bounds
    if (gt(a, b)) { return a; }
    return b;
}

class Counter {
    n: int;
    fn bump() { this.n += 1; }
}

fn main() {
    let dbl: fn(int): int = (x) => x * 2;          // closure params take no types:
    print(apply(dbl, 5));                          //   they come from the target
    print(apply(inc, 5));                          // a named fn works as a value
    print(apply((x) => {
        let y = x * 10;
        return y + 1;
    }, 5));                                        // block body needs `return`
    print(str(maxOf(3, 9, (a, b) => a > b)));      // str(): print does not convert a generic's result

    let c = new Counter();
    let tick: fn() = c.bump;                       // bound method carries its receiver
    tick(); tick();
    print(c.n);                                    // 2: state lives in the object

    let words: string[] = ["pear", "apple", "fig"];
    words.sort((a, b) => a.compare(b));            // strings have no <
    let toLen: fn(string): int = (w) => w.len;     // .map needs a typed closure
    print(words.join(",") + " " + words.map(toLen).reduce(0, (s, n) => s + n));
}
```

- No closure inside a closure. No `async`/`await`. No exceptions. Report a
  failure by returning a sentinel (`false`, `-1`, `null`, `""`) or a result
  object with `ok()`/`error()`. `panic` is for bugs only.
- Generics work on functions, structs and classes. A generic class may only
  extend a non-generic base.

## Modules

```vyto
// geometry.vt, next to main.vt
export const ORIGIN_X: float = 0.0;
export struct Vec { x: float; y: float; }
export fn len2(v: Vec): float { return v.x * v.x + v.y * v.y; }
fn helper() { }                       // not exported: private to this file
```

```js
// main.vt
import { Vec, len2 } from "geometry";             // a sibling file, by stem
import { json_parse, JsonValue } from "vyto/util/json";   // the stdlib
import { Window, Button } from "vyto/ui";         // a directory: resolves to ui/ui.vt
```

- Only named imports exist. There is no `import *` and no default export.
- An import is a re-export, so a module can hand on names it imported.
- Module names are global. A file under a package root is named by its path
  (`vyto_modules/acme/store/store.vt` becomes `acme_store`). Two loose files
  with the same stem are a fatal error.

## Calling C

```js
#link "m"

extern "C" {
    fn cbrt(x: f64): f64;
    fn strlen(s: cstring): clong;
}
// string → cstring: s.cstr()      cstring → string: str(p)
// int → i32: n as i32             array → C pointer: xs as rawptr, plus xs.len as i32
```

Conversions are explicit at every call site. If the C shim declares `long`,
bind it as `clong`, not `i64`, because `long` is 32-bit on Windows. A
`native/src/*.c` file in a package compiles on **every** target, so wrap
platform-specific code in `#ifdef`. Details: `docs/native-bindings.md`.
