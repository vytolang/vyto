#!/usr/bin/env python3
"""A raw-socket WebSocket client for tests/suite/websocket.sh.

Speaks RFC 6455 from scratch (no library), so it checks what vyto's hub puts
on the wire, not what vyto's own client agrees with.

    websocket_check.py PORT GROUP

GROUP is one of: protocol (run the hub with WS_MAX_MESSAGE=100000), liveness
(WS_PING_MS=300 WS_IDLE_MS=1500 WS_CLOSE_MS=1000), slow (WS_MAX_QUEUED=65536 WS_CLOSE_MS=1000),
objs, shutdown (with the server's PID as a third argument), up (a readiness
probe: exits 0 once the hub answers). Prints PASS/FAIL
lines.
"""
import base64
import hashlib
import os
import socket
import struct
import sys
import time

GUID = b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
PORT = int(sys.argv[1])
GROUP = sys.argv[2]
failed = False


def check(name, ok, detail=""):
    global failed
    if ok:
        print("PASS " + name)
    else:
        failed = True
        print("FAIL %s (%s)" % (name, detail))


def frame(op, payload=b"", fin=True, mask=True, rsv=0, length=None):
    b0 = (0x80 if fin else 0) | (rsv << 4) | op
    n = len(payload) if length is None else length
    mb = 0x80 if mask else 0
    if n < 126:
        head = bytes([b0, mb | n])
    elif n < 65536:
        head = bytes([b0, mb | 126]) + struct.pack(">H", n)
    else:
        head = bytes([b0, mb | 127]) + struct.pack(">Q", n)
    if not mask:
        return head + payload
    key = os.urandom(4)
    return head + key + bytes(c ^ key[i & 3] for i, c in enumerate(payload))


def close_body(code, reason=b""):
    return struct.pack(">H", code) + reason


class Ws:
    def __init__(self, path="/ws", headers=None, extra=b"", rcvbuf=None, timeout=5):
        self.s = socket.socket()
        if rcvbuf:
            self.s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, rcvbuf)
        self.s.settimeout(timeout)
        self.s.connect(("127.0.0.1", PORT))
        self.key = base64.b64encode(os.urandom(16)).decode()
        h = {
            "Host": "127.0.0.1:%d" % PORT,
            "Upgrade": "websocket",
            "Connection": "Upgrade",
            "Sec-WebSocket-Key": self.key,
            "Sec-WebSocket-Version": "13",
        }
        for k, v in (headers or {}).items():
            if v is None:
                h.pop(k, None)
            else:
                h[k] = v
        req = "GET %s HTTP/1.1\r\n" % path
        req += "".join("%s: %s\r\n" % kv for kv in h.items()) + "\r\n"
        self.s.sendall(req.encode() + extra)
        self.buf = b""
        while b"\r\n\r\n" not in self.buf:
            got = self.s.recv(65536)
            if not got:
                break
            self.buf += got
        head, _, self.buf = self.buf.partition(b"\r\n\r\n")
        lines = head.decode("latin-1").split("\r\n")
        self.status = int(lines[0].split(" ")[1]) if lines and " " in lines[0] else 0
        self.headers = {}
        for ln in lines[1:]:
            k, _, v = ln.partition(":")
            self.headers[k.strip().lower()] = v.strip()

    def accept_ok(self):
        want = base64.b64encode(hashlib.sha1(self.key.encode() + GUID).digest()).decode()
        return self.headers.get("sec-websocket-accept") == want

    def send(self, data):
        self.s.sendall(data)

    def text(self, t):
        self.send(frame(1, t.encode()))

    def _need(self, n):
        while len(self.buf) < n:
            got = self.s.recv(65536)
            if not got:
                raise EOFError
            self.buf += got

    def recv(self, timeout_raises=False):
        """(fin, opcode, payload, masked), or None on EOF or a timeout (raised
        instead with timeout_raises)."""
        try:
            self._need(2)
            b0, b1 = self.buf[0], self.buf[1]
            n = b1 & 0x7F
            h = 2
            if n == 126:
                self._need(4)
                n = struct.unpack(">H", self.buf[2:4])[0]
                h = 4
            elif n == 127:
                self._need(10)
                n = struct.unpack(">Q", self.buf[2:10])[0]
                h = 10
            masked = bool(b1 & 0x80)
            if masked:
                h += 4
            self._need(h + n)
            payload = self.buf[h:h + n]
            self.buf = self.buf[h + n:]
            return (bool(b0 & 0x80), b0 & 0x0F, payload, masked)
        except socket.timeout:
            if timeout_raises:
                raise
            return None
        except (EOFError, ConnectionResetError):
            return None

    def recv_data(self, answer_pings=True):
        """The next non-ping frame, answering pings on the way."""
        while True:
            f = self.recv()
            if f is None or f[1] != 9:
                return f
            if answer_pings:
                self.send(frame(10, f[2]))

    def eof(self):
        """True when the server closed TCP (after any frames still queued)."""
        try:
            while True:
                got = self.s.recv(65536)
                if not got:
                    return True
        except ConnectionResetError:
            return True
        except socket.timeout:
            return False

    def close(self):
        self.s.close()


def http(path, headers=None):
    w = Ws(path, headers)
    w.close()
    return w


def get(path):
    s = socket.create_connection(("127.0.0.1", PORT), timeout=5)
    s.sendall(("GET %s HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n" % path).encode())
    data = b""
    while True:
        got = s.recv(65536)
        if not got:
            break
        data += got
    s.close()
    return data.partition(b"\r\n\r\n")[2].decode()


def closes():
    return get("/closes").split("\n")


def wait_close(suffix, secs):
    end = time.time() + secs
    while True:
        log = closes()
        if any(l.endswith(suffix) for l in log) or time.time() > end:
            return log
        time.sleep(0.1)


def is_close(f, code, reason=None):
    if f is None or f[1] != 8 or len(f[2]) < 2:
        return False
    if struct.unpack(">H", f[2][:2])[0] != code:
        return False
    return reason is None or f[2][2:] == reason


def describe(f):
    if f is None:
        return "EOF"
    return "fin=%s op=%d masked=%s payload=%r" % (f[0], f[1], f[3], f[2][:60])


def group_protocol():
    # -- handshake
    w = Ws(headers={"Sec-WebSocket-Protocol": "chat.v1, chat.v2"})
    check("ws_handshake_101", w.status == 101, "status %d" % w.status)
    check("ws_handshake_accept", w.accept_ok(), str(w.headers))
    check("ws_handshake_headers",
          w.headers.get("upgrade", "").lower() == "websocket"
          and w.headers.get("connection", "").lower() == "upgrade"
          and "content-length" not in w.headers, str(w.headers))
    check("ws_protocol_server_order", w.headers.get("sec-websocket-protocol") == "chat.v2",
          str(w.headers))

    # -- echo, unmasked from the server
    w.text("hello")
    f = w.recv_data()
    check("ws_echo_text", f is not None and f[1] == 1 and f[2] == b"echo:hello", describe(f))
    check("ws_server_unmasked", f is not None and not f[3], describe(f))
    w.text("proto")
    f = w.recv_data()
    check("ws_protocol_on_conn", f is not None and f[2] == b"proto chat.v2", describe(f))

    # -- fragments with a ping between them
    w.send(frame(1, b"Hel", fin=False) + frame(9, b"pp") + frame(0, b"lo"))
    f1 = w.recv()
    f2 = w.recv()
    check("ws_ping_between_fragments", f1 is not None and f1[1] == 10 and f1[2] == b"pp",
          describe(f1))
    check("ws_fragments_joined", f2 is not None and f2[2] == b"echo:Hello", describe(f2))

    # -- lengths: 16-bit and 64-bit, both ways
    w.text("big 300")
    f = w.recv_data()
    check("ws_len16", f is not None and f[1] == 2 and len(f[2]) == 300, describe(f))
    big = os.urandom(70000)
    w.send(frame(2, big))
    f = w.recv_data()
    check("ws_len64_echo", f is not None and f[2] == big, describe(f))

    # -- client closes; the server echoes and closes TCP
    w.send(frame(8, close_body(1000, b"done")))
    f = w.recv()
    check("ws_close_echoed", is_close(f, 1000), describe(f))
    check("ws_close_tcp", w.eof(), "connection still open")
    w.close()

    # -- server closes; the client answers
    w = Ws()
    w.text("close")
    f = w.recv()
    check("ws_server_close", is_close(f, 4000, b"bye"), describe(f))
    w.send(frame(8, close_body(4000)))
    check("ws_server_close_tcp", w.eof(), "connection still open")
    w.close()

    # -- a frame sent right behind the handshake, in the same write
    w = Ws(extra=frame(1, b"early"))
    f = w.recv_data()
    check("ws_frame_behind_handshake", f is not None and f[2] == b"echo:early", describe(f))
    w.close()

    # -- tag from accept()
    w = Ws("/ws?tag=alice")
    w.text("tag")
    f = w.recv_data()
    check("ws_tag", f is not None and f[2] == b"tag alice", describe(f))
    w.close()

    # -- refusals with their close codes
    def refused(name, data, code):
        w = Ws()
        w.send(data)
        f = w.recv()
        check(name, is_close(f, code) and w.eof(), describe(f))
        w.close()

    refused("ws_unmasked_1002", frame(1, b"hi", mask=False), 1002)
    refused("ws_rsv_1002", frame(1, b"hi", rsv=4), 1002)
    refused("ws_bad_utf8_1007", frame(1, b"\xc0\x80"), 1007)
    refused("ws_close_code_1002", frame(8, close_body(999)), 1002)
    refused("ws_unknown_opcode_1002", frame(3, b""), 1002)
    refused("ws_big_ping_1002", frame(9, b"x" * 126), 1002)
    # Refused on the header alone: the body is never sent.
    refused("ws_too_big_1009", frame(2, b"", length=200000)[:10], 1009)

    # -- no status in the client's close: answered with none
    w = Ws()
    w.send(frame(8, b""))
    f = w.recv()
    check("ws_close_no_status", f is not None and f[1] == 8 and f[2] == b"", describe(f))
    w.close()

    # -- HTTP refusals
    w = http("/ws", {"Upgrade": None, "Connection": "keep-alive"})
    check("ws_refuse_plain_get_400", w.status == 400, "status %d" % w.status)
    w = http("/ws", {"Sec-WebSocket-Version": "8"})
    check("ws_refuse_version_426", w.status == 426
          and w.headers.get("sec-websocket-version") == "13", "%d %s" % (w.status, w.headers))
    w = http("/ws", {"Sec-WebSocket-Key": "short"})
    check("ws_refuse_bad_key_400", w.status == 400, "status %d" % w.status)
    w = http("/ws", {"Origin": "http://evil.example"})
    check("ws_origin_cross_403", w.status == 403, "status %d" % w.status)
    w = http("/ws", {"Origin": "http://127.0.0.1:%d" % PORT})
    check("ws_origin_same_101", w.status == 101, "status %d" % w.status)
    w = http("/ws", {"Origin": None})
    check("ws_origin_absent_101", w.status == 101, "status %d" % w.status)
    w = http("/list", {"Origin": "https://good.example"})
    check("ws_origin_listed_101", w.status == 101, "status %d" % w.status)
    w = http("/list", {"Origin": "http://127.0.0.1:%d" % PORT})
    check("ws_origin_unlisted_403", w.status == 403, "status %d" % w.status)
    w = http("/any", {"Origin": "http://evil.example"})
    check("ws_origin_any_101", w.status == 101, "status %d" % w.status)
    w = http("/ws", {"Sec-WebSocket-Protocol": "other"})
    check("ws_protocol_none_matched", w.status == 101
          and "sec-websocket-protocol" not in w.headers, str(w.headers))

    # -- broadcast, and broadcast to the others
    a, b, c = Ws(), Ws(), Ws()
    a.text("count")
    f = a.recv_data()
    check("ws_count", f is not None and f[2] == b"count 3", describe(f))
    a.text("all hi")
    got = [x.recv_data() for x in (a, b, c)]
    check("ws_broadcast", all(g is not None and g[2] == b"hi" for g in got),
          ", ".join(describe(g) for g in got))
    b.text("others yo")
    got = [x.recv_data() for x in (a, c)]
    check("ws_broadcast_skip", all(g is not None and g[2] == b"yo" for g in got),
          ", ".join(describe(g) for g in got))
    b.text("count")
    f = b.recv_data()
    check("ws_broadcast_skip_sender", f is not None and f[2] == b"count 3", describe(f))
    for x in (a, b, c):
        x.close()

    # -- on_close codes: 1006 when TCP drops with no close frame
    w = Ws()
    w.text("count")
    w.recv_data()
    w.close()
    time.sleep(0.3)
    log = closes()
    check("ws_on_close_1006", any(l.endswith(" 1006 []") for l in log), str(log))
    check("ws_on_close_peer_code", any(l.endswith(" 1000 [done]") for l in log), str(log))
    check("ws_on_close_our_code", any(l.endswith(" 4000 [bye]") for l in log), str(log))
    check("ws_on_close_1002", any(" 1002 [" in l for l in log), str(log))


def group_liveness():
    # WS_PING_MS=300 WS_IDLE_MS=1500: a client that never answers is pinged,
    # then closed 1001 idle; one that answers stays.
    quiet = Ws()
    live = Ws()
    f = quiet.recv()
    check("ws_ping_sent", f is not None and f[1] == 9, describe(f))
    t0 = time.time()
    end = t0 + 2.6
    live_ok = True
    while time.time() < end:
        live.s.settimeout(0.2)
        try:
            g = live.recv(timeout_raises=True)
        except socket.timeout:
            continue
        if g is None or g[1] == 8:
            live_ok = False
            break
        if g[1] == 9:
            live.send(frame(10, g[2]))
    live.s.settimeout(5)
    f = quiet.recv_data(answer_pings=False)
    check("ws_idle_close_1001", is_close(f, 1001, b"idle"), describe(f))
    check("ws_pong_keeps_open", live_ok, "the answering client was closed")
    live.text("still")
    g = live.recv_data()
    check("ws_pong_keeps_open_echo", g is not None and g[2] == b"echo:still", describe(g))
    # No answer to the idle close: abandoned after WS_CLOSE_MS.
    check("ws_close_timeout_abort", quiet.eof(), "still open after the close timeout")
    quiet.close()
    live.close()


def group_slow():
    # A reader that never reads, with a small window, while another client
    # broadcasts: it must be closed with 1013 once WS_MAX_QUEUED is passed.
    # 8 MB: past what the kernel buffers on both sides (tcp_wmem tops out at
    # 4 MB here) so the hub's own queue has to grow.
    slow = Ws(rcvbuf=4096)
    fast = Ws()
    one = frame(1, ("all " + "x" * 1000).encode())
    for i in range(8000):
        fast.send(one)
        if i % 100 == 0:
            # Keep the fast one drained so it is not the slow one.
            fast.s.setblocking(False)
            try:
                while fast.s.recv(1 << 20):
                    pass
            except BlockingIOError:
                pass
            fast.s.setblocking(True)
            fast.s.settimeout(5)
    # It never answers the close, so on_close comes at WS_CLOSE_MS.
    log = wait_close(" 1013 [too slow]", 4)
    check("ws_slow_reader_1013", any(l.endswith(" 1013 [too slow]") for l in log), str(log))
    fast.text("count")
    while True:
        f = fast.recv_data()
        if f is None or f[2].startswith(b"count"):
            break
    check("ws_fast_reader_kept", f is not None and f[2] == b"count 1", describe(f))
    slow.close()
    fast.close()


def group_shutdown():
    # SIGTERM with two connections open: each is sent close 1001. The one that
    # answers is closed at once; the other when WS_CLOSE_MS runs out. The
    # script then checks the server exited by itself.
    import signal
    pid = int(sys.argv[3])
    answers, silent = Ws(), Ws()
    for w in (answers, silent):
        w.text("count")
        w.recv_data()
    os.kill(pid, signal.SIGTERM)
    f = answers.recv_data()
    check("ws_shutdown_1001", is_close(f, 1001, b"server shutting down"), describe(f))
    answers.send(frame(8, close_body(1001)))
    check("ws_shutdown_answered_closes", answers.eof(), "still open")
    g = silent.recv_data(answer_pings=False)
    check("ws_shutdown_1001_silent", is_close(g, 1001), describe(g))
    check("ws_shutdown_silent_abandoned", silent.eof(), "still open")
    answers.close()
    silent.close()


def group_up():
    # The readiness probe: exits 0 once the hub answers HTTP.
    if get("/") != "ok":
        sys.exit(1)


def group_objs():
    time.sleep(0.6)
    got = get("/objs")
    check("ws_objs_released", got == "WsConn=0 WsSession=0 UpgradedConn=0 count=0", got)


{"protocol": group_protocol, "liveness": group_liveness,
 "slow": group_slow, "objs": group_objs, "shutdown": group_shutdown,
 "up": group_up}[GROUP]()
sys.exit(1 if failed else 0)
