# A tiny SMTP server for tests/suite/smtp.sh: one conversation at a time,
# each written to LOGDIR/N.json (envelope, auth, data with dot-stuffing
# undone, whether TLS was on, and every message of the conversation in
# 'messages'). Usage:
#   smtp_responder.py PORTFILE LOGDIR [--starttls CERT KEY] [--refuse-rcpt ADDR]
#                     [--close-after N] [--drop-at-mail K] [--drop-after-data K]
# --close-after N: hang up after a conversation's Nth message, as a server
#   ends an idle connection. --drop-at-mail K: the Kth MAIL of the run is
#   met by hanging up, unanswered (a connection the client thinks alive).
#   --drop-after-data K: the Kth message of the run is read whole, then the
#   line is cut before its 250 (taken or not, the client cannot know).
import json, os, socket, ssl, sys, base64

portfile, logdir = sys.argv[1], sys.argv[2]
opts = sys.argv[3:]
cert = key = None
refuse = None
if '--starttls' in opts:
    i = opts.index('--starttls'); cert, key = opts[i + 1], opts[i + 2]
if '--refuse-rcpt' in opts:
    refuse = opts[opts.index('--refuse-rcpt') + 1].lower()
def opt_int(name):
    return int(opts[opts.index(name) + 1]) if name in opts else 0
close_after, drop_mail, drop_data = opt_int('--close-after'), opt_int('--drop-at-mail'), opt_int('--drop-after-data')
mails = datas = 0

srv = socket.socket(); srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(('127.0.0.1', 0)); srv.listen(8)
with open(portfile + '.tmp', 'w') as f: f.write(str(srv.getsockname()[1]))
os.rename(portfile + '.tmp', portfile)
n = 0

def serve(conn):
    global mails, datas
    rec = {'tls': False, 'auth': None, 'from': None, 'rcpt': [], 'data': None, 'commands': [], 'messages': []}
    cur = {'from': None, 'rcpt': []}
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
            mails += 1
            if drop_mail and mails == drop_mail: rec['dropped'] = 'mail'; break
            rec['from'] = cmd[10:].strip().split(' ')[0]; rec['mail_params'] = cmd[10:].strip().split(' ')[1:]
            cur = {'from': rec['from'], 'rcpt': []}; say('250 ok')
        elif verb == 'RCPT':
            a = cmd[8:].strip()
            if refuse and refuse in a.lower(): say('550 no such user')
            else: rec['rcpt'].append(a); cur['rcpt'].append(a); say('250 ok')
        elif verb == 'DATA':
            say('354 go'); body = []
            while True:
                l = f.readline()
                if not l or l == b'.\r\n': break
                if l.startswith(b'.'): l = l[1:]
                body.append(l)
            rec['data'] = b''.join(body).decode('utf-8', 'replace')
            cur['data'] = rec['data']; rec['messages'].append(cur); cur = {'from': None, 'rcpt': []}
            datas += 1
            if drop_data and datas == drop_data: rec['dropped'] = 'data'; break
            say('250 queued')
            if close_after and len(rec['messages']) >= close_after: rec['closed'] = True; break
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
