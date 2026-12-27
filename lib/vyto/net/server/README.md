# vyto/net/server

An HTTP/1.1 server: a reactor per worker, one worker per core, no threads.

```vyto
import { server } from "vyto/net/server";

fn main() {
    let s = server(8080);
    s.get("/health", (req, res) => { res.text(200, "ok"); });
    s.get("/users/:id", (req, res) => { res.text(200, req.param("id")); });
    s.post("/echo", (req, res) => { res.text(200, req.bodyText()); });
    s.run();
}
```

`run()` pre-forks one worker per core. `runSingle()` runs one reactor in this
process — the right mode for tests and for a debugger.

## Inside another loop: `start()` and `step()`

A program that already has a loop — a window's, say — cannot hand it to
`runSingle()`. `start()` binds and sets the reactor up without entering it;
`step(timeout_ms)` then takes one turn (0 = never wait) and returns how many
sockets were ready, or -1 once it has stopped and drained. `runSingle()` is
exactly `start()` and `step()` in a loop, so both paths are one code path.

```vyto
srv.watchFds((fd) => { ids.set(`{fd}`, win.add_poll_fd(fd, () => { srv.step(0); }, true)); },
             (fd) => { win.remove_poll_source(ids.get_or(`{fd}`, -1)); ids.remove(`{fd}`); });
srv.start();
```

`watchFds(add, drop)` reports the listener at `start()` and each connection as
it is accepted and as it goes, so the loop wakes on exactly those sockets. Per
socket, not one handle for the set, because Win32's window loop waits on
sockets one by one (`WSAEventSelect`, at most 63); on Linux one epoll fd would
have done, but this is the shape both can use. Handlers then run on the loop's
own thread, between its events.

The same pair lets one process be **server and client at once** — an
`HttpPool` polled with `poll(0)` and the server stepped in turn
(`examples/122_server_step.vt`). A blocking `Request.send()` to your own
server deadlocks: nothing steps it.

## Windows

Builds and serves on windows-x64 (`examples/91_server.vt` and
`122_server_step.vt` are in the Windows slice). There is no fork, so `run()`
is `runSingle()` there. The OS calls the server makes outside `vyto/net/socket`
go through `native/src/server_shim.c`: static files are opened in binary mode
with 64-bit offsets, and `sendfile` is a read and a send.

## Two axes, both needed

**Reactor** — one `PollSet` (epoll, `poll(2)` elsewhere) holding thousands of
connections per process. Without it a slow client stalls every other client,
which is an availability problem before it is a throughput one.

**Pre-fork** — `SO_REUSEPORT`, one worker per core, kernel-balanced accepts.
Workers share nothing, so refcounts stay non-atomic; threads would force atomic
RC on every object in the program to benefit this one module. Given Vyto has no
thread model, pre-fork is not a preference, it is the only route to multi-core.

A supervisor re-forks any worker that dies, so a handler `panic` costs one
worker rather than the service.

On Linux a worker gets SIGTERM when its supervisor exits, however the
supervisor ended, so killing the supervisor stops the server and no worker is
left holding the port. Other POSIX systems have no equivalent: there, stop the
workers too (`tests/suite/prefork.sh`).

## Request and response

`ServerRequest` is a **view** over the receive buffer. Headers are recorded as
`(offset, len)` pairs and nothing is allocated per header; an accessor
materialises a string only when a handler asks for one. The view is valid while
the handler runs: a request kept after it reads as empty (no path, headers or
body), because the buffer is then reused for other connections.

```vyto
req.method()          req.path()            req.query()
req.header("Accept")  req.hasHeader(...)    req.headerCount()
req.param("id")       req.queryParam("n")
req.body()            req.bodyText()
```

`ServerResponse` builds into the reactor's output buffer.

```vyto
res.text(200, "hi")   res.html(200, doc)    res.json(200, encoded)
res.header(k, v)      res.redirect(302, "/elsewhere")
```

`Date` is emitted automatically on every response from a per-second cache
(RFC 7231 requires it); a handler that sets its own wins and no duplicate is
sent. A `header()` value containing CR, LF or a NUL byte is dropped rather
than escaped — CR and LF are the response-splitting defence, which means a
handler cannot introduce one by echoing user input, and a NUL is invalid in a
header value.

`Connection: close` is sent on the reply that ends a connection. An HTTP/1.1
connection is persistent unless it says otherwise, so a reply that keeps one
carries no `Connection` header; only an HTTP/1.0 client that asked for
keep-alive is told `Connection: keep-alive`. `examples/132_server_wire.vt`
checks the bytes of every reply on both the reactor and the blocking path.

## Limits

Every hostile-input cap lives in one auditable block, enforced **before**
allocation:

```vyto
let L = new Limits();
L.max_header_count  = 100;
L.max_header_bytes  = 32 * 1024;
L.max_body_bytes    = 1024 * 1024;
L.recv_timeout_ms   = 15000;      // the Slowloris bound
L.max_keepalive_reqs = 1000;
s.withLimits(L);
```

Also tunable on the server: `withWorkers(n)`, `withMaxConns(n)`,
`withBacklog(n)`, `bindHost(h)`.

**Memory per connection.** Between requests a connection holds no buffer. Each
reactor lends the connection it is driving one 16 KB receive buffer and one
output buffer, and takes them back when the drive ends. A connection keeps a
buffer of its own only for what is still in flight: a request still arriving,
the head of a streamed upload, or output the socket would not take yet. That
buffer starts at 2 KB and doubles toward `max_request_line + max_header_bytes`
(plus the body limit) on demand; the cap is the security bound, not the
allocation. 15,000 kept-alive connections that each fetched a 5 KB reply cost
5.5 MB, against 158 MB when every connection kept its own
(`examples/135_server_shared_buffers.vt`).

## Status

**The protocol gaps this section used to list are fixed.** `HEAD` sends no body,
duplicate and conflicting `Content-Length` is refused, `Host` is required on
1.1, `Expect: 100-continue` gets its interim response, absolute-form targets
match, header names are tchar-validated, and percent-decoding plus dot-segment
normalisation happen before routing. `Transfer-Encoding` is still refused with
501 rather than mis-framed — deliberately, since guessing at framing is the
request-smuggling class of bug.

**Signals** (2026-12-24). `run()` and `runSingle()` drain on `SIGTERM` and
`SIGINT`: the listener closes, connections idle between requests close at
once, and requests in progress finish within `withDrainMs()` (10 s), then the
call returns true. Under `run()` the supervisor stops re-forking, sends each
worker `SIGTERM`, and waits for them (killing what is left past the budget
plus 2 s). Repeated `SIGTERM`s are one stop, since a service manager may
signal every process; a second `SIGINT` (Ctrl+C twice) ends the drain at
once. `withSignalDrain(false)` keeps the default actions. A server stepped
from an app's own loop (`start()` + `step()`) installs nothing, so the app
keeps its signals; `drainOnSignals()` opts in. A worker's buffered log lines
are flushed before it exits (they used to be lost when stdout was a file).
`tests/suite/server_signal.sh` checks all of it.

**Idle hook** (2026-12-27). `onIdle(fn())` runs just before the reactor waits
for its next event, when its loop ends, and before each fork. It exists for a
buffered log: a `vyto/util/log` `Logger` with `batched()` flushed here writes
each turn's records in one write, whole, so the workers sharing a log never
tear each other's lines; none waits on an idle server; none is copied into a
forked worker. vytoweb's access log uses it.

What is genuinely still missing, and each is core:

- **Chunked request bodies** (501, above).
- **TLS.** Terminate upstream.
- **Cross-worker aggregation.** Pre-fork workers share nothing, so `ServerStats`
  is per worker and any cache is too.

Access logging and metrics are **seams, not gaps**: `onRequest(req, status,
bytes, us)` and `ServerStats` ship, and the format, sink and `/metrics`
endpoint are user-space by design — see "what belongs in this server" in
`local/docs/HTTP.md`, which also carries the measurements and roadmap.

Tested by `examples/91_server.vt` (with `122_server_step.vt` for the stepped
reactor) — 32 assertions over routing, parsing, limits,
buffer growth, and the framing rules, with the security-critical subset promoted
from `local/bench/http/srv_proto.vt`. The concurrency cases (many simultaneous
connections, a stalled client not blocking a healthy one, worker resurrection)
are not deterministic enough for the golden suite and live beside it in
`local/bench/http/`.
