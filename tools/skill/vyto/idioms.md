# Idioms to copy

Every block here is a complete program that `tools/skill/check.sh` builds.
Start from the closest one rather than from memory.

## A command-line tool

`parse()` returns false for both bad input and `--help`, and `report()` and
`exitCode()` tell the two apart.

```vyto
import { Cli } from "vyto/cli";
import { exit } from "vyto/os";
import { file_exists } from "vyto/io/file";

fn main() {
    let c = new Cli("count", "count lines that contain a word");
    c.option("word", "the word to look for").short("w").dflt("TODO");
    c.flag("quiet", "print only the number").short("q");
    c.positional("file", "file to scan");
    if (!c.parse(args())) { print(c.report()); exit(c.exitCode()); }

    let path = c.get("file");
    // readfile panics on a missing path or a directory, so a user path is checked first
    if (!file_exists(path) || isdir(path)) { print("count: not a file: " + path); exit(2); }
    let text = readfile(path);
    let n = 0;
    for (let line in text.lines()) {
        if (line.contains(c.get("word"))) { n += 1; }
    }
    if (c.on("quiet")) { print(n); } else { print(`{n} lines contain {c.get("word")}`); }
}
```

## Files: guarded reads, safe listing, atomic-ish save

```vyto
import { file_exists, dir_readable, file_mkdirs, file_rename, path_join } from "vyto/io/file";
import { getenvOr } from "vyto/os";

// Every outside path goes through one guard before a builtin can panic on it.
fn readTextOr(path: string, fallback: string): string {
    if (!file_exists(path) || isdir(path)) { return fallback; }
    return readfile(path);
}

fn listOrEmpty(dir: string): string[] {
    if (!isdir(dir) || !dir_readable(dir)) { return []; }   // isdir alone passes on /root
    let names = listdir(dir);                                // sorted, and includes ".."
    return names.filter((n) => n != "..");
}

// Write a temp file, then rename it over the target, so a crash never leaves
// a half-written config.
fn save(path: string, text: string): bool {
    let tmp = path + ".tmp";
    if (!writefile(tmp, text)) { return false; }
    return file_rename(tmp, path);
}

fn main() {
    let dir = getenvOr("APP_DIR", "/tmp/vyto-skill-demo");
    if (!file_mkdirs(dir)) { print("cannot create " + dir); return; }
    let cfg = path_join(dir, "app.conf");
    print(readTextOr(cfg, "(no config yet)"));
    print(save(cfg, "theme=dark\n"));
    print(listOrEmpty(dir).len);
}
```

## JSON in and out

```vyto
import { json_parse, jobj, jarr, jstr, jint } from "vyto/util/json";

fn main() {
    let v = json_parse("{\"name\":\"ada\",\"tags\":[\"x\",\"y\"],\"age\":36}");
    if (v.parseError() != "") { print("bad json: " + v.parseError()); return; }
    print(v.get("name").asString() + " " + v.get("age").asInt());
    for (let i in 0..v.get("tags").len()) { print(v.get("tags").at(i).asString()); }
    print(v.get("missing").isNull());         // a missing key gives a null value, not a panic

    let out = jobj();
    out.set("id", jint(7));
    let list = jarr();
    list.append(jstr("a"));
    out.set("list", list);
    print(out.stringify());                   // {"id":7,"list":["a"]}
}
```

## SQLite with the query builder

Values always go through `dbText`/`dbInt`, the builders or `raw(sql, params)`.
Never paste them into the SQL string.

```vyto
import { Db, Value, select, insert, table, dbText, dbInt } from "vyto/db";
import { sqliteMemory } from "vyto/db/sqlite";

fn main() {
    let db = new Db(sqliteMemory());          // a file: new Db(sqlite("app.db"))
    let t = table("users").ifNotExists();
    t.id();
    t.text("name").notNull();
    t.integer("age");
    db.execAll(t.statements(db.dialect()));

    let tx = db.begin();
    db.exec(insert("users").set("name", dbText("ada")).set("age", dbInt(36)));
    db.exec(insert("users").set("name", dbText("bob")).set("age", dbInt(41)));
    if (!tx.commit()) { print("commit failed: " + tx.error()); return; }

    let r = db.one(select("users").where("name", dbText("ada")));
    if (r.exists()) { print(r.getStr("name") + " " + r.getInt("age")); }

    let params: Value[] = [dbInt(40)];
    let rows = db.raw("SELECT name FROM users WHERE age > ? ORDER BY name", params);
    if (!rows.ok()) { print(rows.error()); return; }
    for (let i in 0..rows.len()) { print(rows.at(i).getStr("name")); }
    db.close();
}
```

## HTTP client

```vyto
import { http_get } from "vyto/net/http";

fn main() {
    let res = http_get("https://example.com/api/items")
        .header("Accept", "application/json")
        .query("page", "1")
        .send();
    if (!res.ok()) { print("HTTP " + res.status()); return; }
    let body = res.json();
    print(body.get("count").asInt());
}
```

## HTTP server

The handler state lives in a class, and a bound method is passed as the
handler. A closure cannot update a captured `int`.

```vyto
import { server, ServerRequest, ServerResponse } from "vyto/net/server";

class App {
    hits: int;
    fn health(req: ServerRequest, res: ServerResponse) {
        this.hits += 1;
        res.text(200, "ok " + this.hits);
    }
}

fn main() {
    let app = new App();
    let s = server(8080);
    s.get("/health", app.health);
    s.get("/users/:id", (req, res) => { res.text(200, "user " + req.param("id")); });
    s.post("/echo", (req, res) => { res.json(200, req.bodyText()); });
    s.run();
}
```

## A UI window

Mutable state goes in an object. After changing a widget's field, call
`invalidate()`.

```vyto
import { Window, Column, Row, Label, Button, TextField } from "vyto/ui";

class State {
    count: int;
    label: Label;
    fn init(l: Label) { this.count = 0; this.label = l; }
    fn bump(by: int) {
        this.count += by;
        this.label.text = "count = " + this.count;
        this.label.invalidate();               // changing a field does not repaint
    }
}

fn main() {
    let win = new Window("Counter", 360, 200);
    let st = new State(new Label("count = 0"));
    let plus = new Button("+1");
    let minus = new Button("-1");
    plus.onClick = (b) => st.bump(1);
    minus.onClick = (b) => st.bump(-1);
    win.root = new Column([st.label, new Row([minus, plus]), new TextField("type here")]);
    win.run();                                 // also tears handlers down on exit
}
```

For anything bigger, read `lib/vyto/ui/README.md` (layout, skins, reactive
binding with `win.watch`) and `docs/events.md` (timers, poll sources).

## Building big output and bulk data

```vyto
import { stringBuilder } from "vyto/util/text";

// One growing buffer, not a fresh string per `+`.
fn csvOf(ids: int[], names: string[]): string {
    let sb = stringBuilder(64 * ids.len);
    for (let i in 0..ids.len) {
        sb.appendInt(ids[i]).append(",").append(names[i]).append("\n");
    }
    return sb.toString();
}

// Parallel typed arrays instead of an object per row: one buffer per column.
class Points {
    xs: float[];
    ys: float[];
    fn init(n: int) { this.xs = []; this.ys = []; this.xs.reserve(n); this.ys.reserve(n); }
    fn add(x: float, y: float) { this.xs.push(x); this.ys.push(y); }
}

fn main() {
    print(csvOf([1, 2], ["ada", "bob"]));
    let p = new Points(1000000);
    for (let i in 0..1000000) { p.add(i as float, (i * 2) as float); }
    print(p.xs.len);
}
```

## A protocol line (CRLF)

```vyto
fn statusLine(code: int, reason: string): string {
    return "HTTP/1.1 " + code + " " + reason + "\r\n";    // "..." processes escapes
}

fn main() {
    let hdr = `X-Id: {1 + 1}\r\n`;                         // a template takes the same escapes
    print(statusLine(200, "OK").len + hdr.len);
}
```

## Error reporting without exceptions

Return a result object. Keep `panic` for broken invariants.

```vyto
import { parse_int } from "vyto/util/parse";

class Parsed {
    ok: bool;
    value: int;
    err: string;
}

fn parsePort(s: string): Parsed {
    let r = new Parsed();
    let out: int[] = [0];
    if (!parse_int(s, out)) { r.err = "not a number: " + s; return r; }
    if (out[0] < 1 || out[0] > 65535) { r.err = "out of range: " + s; return r; }
    r.ok = true;
    r.value = out[0];
    return r;
}

fn main() {
    let p = parsePort("80x");
    if (!p.ok) { print(p.err); }
    print(parsePort("8080").value);
}
```
