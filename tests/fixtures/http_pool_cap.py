# A keep-alive HTTP/1.1 server for tests/suite/http_pool.sh that counts TCP
# connections: how many it accepted, and the most open at one time. Only
# connections that carry a test request count, not the script's /stats and
# /reset calls.
#
#     python3 http_pool_cap.py PORT_FILE
#
#     GET /?ms=N      answers "ok" after N milliseconds (default 3)
#     GET /stats      {"conns": connections accepted, "max_open": most open at
#                     once, "max_active": most requests being answered at once,
#                     "reqs": answered}
#
# max_active is the exact measure of a connection cap: each request in
# progress holds a connection. max_open can run one or two over when the
# client closes each connection (atMostOnce): the server sees a close a moment
# after the client has already opened the next one.
#     GET /reset      zeroes them
import json, sys, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse, parse_qs

lock = threading.Lock()
st = {"conns": 0, "open": 0, "max_open": 0, "active": 0, "max_active": 0, "reqs": 0}

class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    counted = False
    def count(self):
        if self.counted:
            return
        self.counted = True
        with lock:
            st["conns"] += 1
            st["open"] += 1
            st["max_open"] = max(st["max_open"], st["open"])
    def finish(self):
        if self.counted:
            with lock:
                st["open"] -= 1
        super().finish()
    def log_message(self, *a):
        pass
    def reply(self, body):
        b = body.encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/plain")
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)
    def do_GET(self):
        u = urlparse(self.path)
        if u.path == "/stats":
            with lock:
                self.reply(json.dumps({k: st[k] for k in ("conns", "max_open", "max_active", "reqs")}))
            return
        if u.path == "/reset":
            with lock:
                st["conns"] = 0; st["max_open"] = st["open"]; st["max_active"] = 0; st["reqs"] = 0
            self.reply("reset")
            return
        self.count()
        ms = int(parse_qs(u.query).get("ms", ["3"])[0])
        with lock:
            st["active"] += 1
            st["max_active"] = max(st["max_active"], st["active"])
        time.sleep(ms / 1000.0)
        with lock:
            st["active"] -= 1
            st["reqs"] += 1
        try:
            self.reply("ok")
        except OSError:
            pass   # the client gave up (a timeout test): nothing to answer

class S(ThreadingHTTPServer):
    daemon_threads = True
    request_queue_size = 2048

srv = S(("127.0.0.1", 0), H)
with open(sys.argv[1], "w") as f:
    f.write("%d\n" % srv.server_address[1])
srv.serve_forever()
