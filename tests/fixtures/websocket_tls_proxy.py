#!/usr/bin/env python3
"""A TLS terminator in front of websocket_hub.vt, for tests/suite/websocket.sh.

    websocket_tls_proxy.py PORT_FILE CERT KEY HUB_PORT

Listens on 127.0.0.1 (a free port, written to PORT_FILE), decrypts, and pipes
each connection to the hub in plain text, a thread per direction.
"""
import socket
import ssl
import sys
import threading

port_file, cert, key, hub = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4])
ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.load_cert_chain(cert, key)
ls = socket.socket()
ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
ls.bind(("127.0.0.1", 0))
ls.listen(16)
with open(port_file, "w") as f:
    f.write("%d\n" % ls.getsockname()[1])


def pipe(src, dst):
    try:
        while True:
            data = src.recv(65536)
            if not data:
                break
            dst.sendall(data)
    except (OSError, ssl.SSLError):
        pass
    for s in (src, dst):
        try:
            s.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass


def serve(raw):
    try:
        tls = ctx.wrap_socket(raw, server_side=True)
    except (OSError, ssl.SSLError):
        raw.close()   # a client that refused our certificate
        return
    up = socket.create_connection(("127.0.0.1", hub))
    threading.Thread(target=pipe, args=(up, tls), daemon=True).start()
    pipe(tls, up)


while True:
    c, _ = ls.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
