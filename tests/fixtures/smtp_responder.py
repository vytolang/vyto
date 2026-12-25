# A tiny SMTP server for tests/suite/smtp.sh: one conversation at a time,
# each written to LOGDIR/N.json (envelope, auth, data with dot-stuffing
# undone, whether TLS was on). Usage:
#   smtp_responder.py PORTFILE LOGDIR [--starttls CERT KEY] [--refuse-rcpt ADDR]
import json, os, socket, ssl, sys, base64

portfile, logdir = sys.argv[1], sys.argv[2]
opts = sys.argv[3:]
cert = key = None
refuse = None
if '--starttls' in opts:
    i = opts.index('--starttls'); cert, key = opts[i + 1], opts[i + 2]
if '--refuse-rcpt' in opts:
    refuse = opts[opts.index('--refuse-rcpt') + 1].lower()

srv = socket.socket(); srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(('127.0.0.1', 0)); srv.listen(8)
with open(portfile + '.tmp', 'w') as f: f.write(str(srv.getsockname()[1]))
os.rename(portfile + '.tmp', portfile)
n = 0

def serve(conn):
    rec = {'tls': False, 'auth': None, 'from': None, 'rcpt': [], 'data': None, 'commands': []}
    f = conn.makefile('rb')
    def say(s): conn.sendall((s + '\r\n').encode())
    say('220 test ESMTP')
    while True:
        line = f.readline()
        if not line: break
        cmd = line.decode('latin-1').rstrip('\r\n')
        verb = cmd.split(' ')[0].upper()
        rec['commands'].append(verb)
        if verb in ('EHLO', 'HELO'):
            caps = ['250-test', '250-AUTH PLAIN LOGIN', '250-8BITMIME']
            if cert and not rec['tls']: caps.append('250-STARTTLS')
            caps.append('250 SIZE 1000000')
            conn.sendall(('\r\n'.join(caps) + '\r\n').encode())
        elif verb == 'STARTTLS' and cert:
            say('220 go ahead')
            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER); ctx.load_cert_chain(cert, key)
            conn = ctx.wrap_socket(conn, server_side=True)
            f = conn.makefile('rb'); rec['tls'] = True
        elif verb == 'AUTH':
            parts = cmd.split(' ')
            if parts[1].upper() == 'PLAIN':
                tok = parts[2] if len(parts) > 2 else None
                if tok is None:
                    say('334 '); tok = f.readline().decode().strip()
                rec['auth'] = base64.b64decode(tok).decode('utf-8', 'replace').split('\0')[1:]
                say('235 ok')
            else:
                say('334 VXNlcm5hbWU6'); u = base64.b64decode(f.readline().strip()).decode()
                say('334 UGFzc3dvcmQ6'); p = base64.b64decode(f.readline().strip()).decode()
                rec['auth'] = [u, p]; say('235 ok')
        elif verb == 'MAIL':
            rec['from'] = cmd[10:].strip().split(' ')[0]; rec['mail_params'] = cmd[10:].strip().split(' ')[1:]; say('250 ok')
        elif verb == 'RCPT':
            a = cmd[8:].strip()
            if refuse and refuse in a.lower(): say('550 no such user')
            else: rec['rcpt'].append(a); say('250 ok')
        elif verb == 'DATA':
            say('354 go'); body = []
            while True:
                l = f.readline()
                if not l or l == b'.\r\n': break
                if l.startswith(b'.'): l = l[1:]
                body.append(l)
            rec['data'] = b''.join(body).decode('utf-8', 'replace'); say('250 queued')
        elif verb == 'QUIT':
            say('221 bye'); break
        elif verb == 'RSET' or verb == 'NOOP':
            say('250 ok')
        else:
            say('502 not implemented')
    return rec

while True:
    conn, _ = srv.accept()
    try: rec = serve(conn)
    except Exception as e: rec = {'error': str(e)}
    n += 1
    with open(os.path.join(logdir, '%d.json' % n), 'w') as f: json.dump(rec, f)
    try: conn.close()
    except Exception: pass
