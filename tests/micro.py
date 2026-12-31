"""Loopback fixtures for both the static and DLL implementations of net.h."""
import gzip
import subprocess
import sys
import tempfile
import threading
import time
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path


body = bytes(i % 251 for i in range(65536))
compressed = gzip.compress(body)
requests = []

# A one-pixel frame with both palettes and misleading delimiters in a comment.
palette = b'\0\0\0\xff\xff\xff'
screen = b'GIF89a\1\0\1\0\x80\0\0' + palette
frame = b',\0\0\0\0\1\0\1\0\x80' + palette + b'\2\2\x44\1\0'
first = screen + b'!\xfe\3,;\0\1!\0' + frame
animation = first + frame * 4096 + b';'


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        requests.append((self.path, self.client_address[1]))
        if (self.path not in ('/307', '/308') or self.rfile.read(int(self.headers['Content-Length'])) != b'sample=one'
                or self.headers.get('Origin') != 'http://' + self.headers.get('Host', '')
                or self.headers.get('Content-Type') != 'application/x-www-form-urlencoded'):
            return self.send_error(400)
        self.send_response(int(self.path[1:]))
        self.send_header('Location', '/resend')
        self.send_header('Content-Length', '0')
        self.end_headers()

    def do_GET(self):
        requests.append((self.path, self.client_address[1]))
        # Leave close-delimited and intentionally truncated fixtures on EOF.
        self.close_connection = self.path not in ('/empty', '/chunk', '/deflate', '/close', '/extra', '/legacy')

        def send(headers, payload=b''):
            self.wfile.write(b'HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n' + headers + b'\r\n' + payload)

        if (self.headers.get('Host') not in ('127.0.0.1:%d' % self.server.server_port,
                                             'localhost:%d' % self.server.server_port) or
                self.headers.get('Connection') != 'keep-alive' or
                not self.headers.get('User-Agent', '').endswith(' Brisa/2.1')):
            self.send_error(400)
        elif self.path == '/verification':
            self.wfile.write(b'HTTP/1.1 403 Forbidden\r\nCf-Mitigated: challenge\r\nContent-Length: 0\r\n\r\n')
        elif self.path == '/denied':
            self.send_error(403)
        elif self.path.startswith('/document-'):
            headers = b'HTTP/1.1 403 Forbidden\r\nContent-Type: text/html; charset=utf-8\r\n'
            if self.path != '/document-error':
                headers += b'Cf-Mitigated: challenge\r\n'
            if self.path == '/document-chunk':
                self.wfile.write(headers + b'Transfer-Encoding: chunked\r\nContent-Encoding: gzip\r\n\r\n' +
                                 b'%x\r\n' % len(compressed) + compressed + b'\r\n0\r\n\r\n')
            else:
                self.wfile.write(headers + b'Content-Length: 65536\r\n\r\n' + body)
        elif self.path == '/start':
            self.wfile.write(b'HTTP/1.1 302 Found\r\nLocation: /dir/../chunk\r\n\r\n')
        elif self.path == '/loop':
            self.wfile.write(b'HTTP/1.1 307 Redirect\r\nLocation: /loop\r\n\r\n')
        elif self.path == '/chunk':
            self.wfile.write(b'HTTP/1.1 103 Early Hints\r\n\r\n')
            chunks = [compressed[i:i + 23] for i in range(0, len(compressed), 23)]
            send(b'Transfer-Encoding: chunked\r\nContent-Encoding: gzip\r\n',
                 b''.join(b'%x;ext=1\r\n' % len(c) + c + b'\r\n' for c in chunks) + b'0\r\nTest: ok\r\n\r\n')
        elif self.path == '/deflate':
            data = zlib.compress(body)
            send(b'Content-Length: %d\r\nContent-Encoding: deflate\r\n' % len(data), data)
        elif self.path == '/A%20b/%C3%B1?q=%2B%25':
            send(b'', body)
        elif self.path == '/badgzip':
            send(b'Content-Encoding: gzip\r\n', compressed[:-1])
        elif self.path == '/truncated':
            send(b'Content-Length: 65537\r\n', body)
        elif self.path == '/conflict':
            send(b'Content-Length: 0\r\nTransfer-Encoding: chunked\r\n', b'0\r\n\r\n')
        elif self.path == '/badchunk':
            send(b'Transfer-Encoding: chunked\r\n', b'1\r\n\x00\r\n')
        elif self.path == '/empty':
            send(b'Content-Length: 0\r\n')
        elif self.path == '/close':
            send(b'Content-Length: 0\r\nConnection: keep-alive, ClOsE\r\n')
        elif self.path == '/legacy':
            self.wfile.write(b'HTTP/1.0 200 OK\r\nContent-Length: 0\r\n\r\n')
        elif self.path == '/extra':
            send(b'Content-Length: 0\r\n', b'HTTP/1.1 404 Unexpected\r\n\r\n')
        elif self.path == '/stale':
            # Retire the socket *after* receiving a second GET. A new socket succeeds.
            if requests[-2][1] != self.client_address[1]:
                send(b'Content-Length: 0\r\n')
        elif self.path == '/retire':
            return
        elif self.path == '/partial':
            self.wfile.write(b'HTTP/1.1 20')
        elif self.path == '/slow':
            send(b'Content-Length: 1\r\n')
            time.sleep(3)
        elif self.path.startswith('/gif-'):
            case = self.path[5:]
            mime = b'image/gifx' if case == 'other' else b'Image/Gif ; test=1'
            header = b'HTTP/1.1 200 OK\r\nContent-Type: ' + mime + b'\r\n'
            if case in ('chunk', 'badchunk', 'limit'):
                self.close_connection = case != 'chunk'
                chunks = [first[i:i+1] for i in range(len(first))] + [animation[len(first):]]
                data = b''.join(b'%x\r\n' % len(c) + c + b'\r\n' for c in chunks)
                end = b'Z\r\n' if case == 'badchunk' else b'0\r\nTest: ok\r\n\r\n'
                self.wfile.write(header + b'Transfer-Encoding: chunked\r\n\r\n' + data + end)
            elif case == 'eof':
                self.wfile.write(header + b'\r\n' + animation)
            else:
                self.close_connection = case != 'fixed'
                data = animation
                if case == 'gzip':
                    header += b'Content-Encoding: gzip\r\n'
                    data = gzip.compress(data)
                if case == 'partial':
                    data = first[:-1]
                if case == 'bounds':
                    data = screen + b',\1' + frame[2:] + b';'
                if case == 'empty':
                    data = first[:-4] + b'\0;'
                if case == 'signature':
                    data = b'NOTGIF' + first[6:]
                header += b'Content-Length: %d\r\n\r\n' % len(data)
                if case in ('short', 'slow'):
                    data = first
                self.wfile.write(header + data)
                if case == 'slow':
                    time.sleep(3)
        else:
            self.send_error(404)


with ThreadingHTTPServer(('127.0.0.1', 0), Handler) as server:
    threading.Thread(target=server.serve_forever, daemon=True).start()

    def check(path, expected, *args, limit=65536):
        url = 'http://127.0.0.1:%d/%s' % (server.server_port, path)
        p = subprocess.run([sys.argv[1], '--pattern', '--limit=%d' % limit, *args, url],
                           capture_output=True, timeout=2)
        assert p.returncode == int(expected.startswith(b'FAIL')) and expected in p.stdout, (path, p)
        if '--cancel' in args:
            assert b'canceled' in p.stdout, p
        if path in ('denied', 'verification'):
            assert (b'browser verification' in p.stdout) == (path == 'verification'), p
        if '--document' in args:
            assert (b'verification=1' in p.stdout) == (path != 'document-error'), p

    for path in ('start', 'deflate', 'A b/ñ?q=%2B%#ignored'):
        check(path, b'OK 200 65536 text/plain')
    check('empty', b'OK 200 0', limit=0)
    for path in ('badgzip', 'truncated', 'conflict', 'badchunk'):
        check(path, b'FAIL 200 0', limit=100000)
    check('chunk', b'FAIL 200 0', limit=65535)
    check('slow', b'FAIL 200 0', '--cancel')
    check('loop', b'FAIL 307 0')
    check('missing', b'FAIL 404 0')
    check('denied', b'FAIL 403 0')
    check('verification', b'FAIL 403 0')
    for path in ('document-chunk','document-error','document-fixed'):
        check(path, b'OK 403 65536 text/html', '--document')
        check(path, b'FAIL 403 0', '--document', limit=65535)
        check(path, b'FAIL 403 0')
    for code in ('307','308'):
        requests.clear()
        check(code, f'FAIL {code} 0'.encode(), '--submit')
        assert [path for path, port in requests] == ['/'+code], requests

    with tempfile.TemporaryDirectory() as tmp:
        saved = Path(tmp) / 'body.bin'
        base = 'http://127.0.0.1:%d/' % server.server_port
        for case in ('fixed', 'chunk', 'eof', 'other', 'gzip'):
            requests.clear()
            urls = [base + 'gif-' + case]
            if case in ('fixed', 'chunk'):
                urls.append(base + 'empty')
            subprocess.run([sys.argv[1], '--save=' + str(saved), *urls], check=True,
                           capture_output=True, timeout=3)
            assert saved.read_bytes() == (animation if case in ('other', 'gzip') else first), case
            saved.unlink()
            assert len(requests) == len(urls) and len({port for _, port in requests}) == 1, requests
    for case in ('badchunk', 'partial', 'short', 'bounds', 'empty', 'signature'):
        check('gif-' + case, b'FAIL 200 0', limit=len(animation))
    check('gif-slow', b'FAIL 200 0', '--cancel', limit=len(animation))
    check('gif-limit', b'FAIL 200 0', limit=len(animation) - 1)
    print('GIF: 13 loopback checks passed')

    # Close the transport between two keep-alive requests in the same process.
    # The DLL client also verifies that the module disappears and loads again.
    requests.clear()
    url = 'http://127.0.0.1:%d/deflate' % server.server_port
    p = subprocess.run([sys.argv[1], '--pattern', url, '--close', url],
                       capture_output=True, timeout=5)
    assert p.returncode == 0 and p.stdout.count(b'OK 200 65536 text/plain') == 2, p
    assert [path for path, _ in requests] == ['/deflate', '/deflate'], requests
    assert requests[0][1] != requests[1][1], requests
    print('micro: transport close and reopen passed')

    def sequence(paths, sockets, failures=0, origins=None, recorded=None):
        requests.clear()
        origins = origins or ['127.0.0.1:%d' % server.server_port] * len(paths)
        urls = ['http://%s/%s' % pair for pair in zip(origins, paths)]
        p = subprocess.run([sys.argv[1], '--pattern', *urls], capture_output=True, timeout=5)
        assert p.returncode == int(bool(failures)), (paths, p)
        assert p.stdout.count(b'OK 200') == len(paths) - failures, (paths, p)
        assert [path[1:] for path, _ in requests] == (recorded or paths), requests
        ports = [port for _, port in requests]
        assert [ports.index(port) for port in ports] == sockets, requests

    sequence(['empty', 'deflate', 'chunk', 'empty'], [0, 0, 0, 0])
    for path in ('close', 'extra', 'legacy', 'A b/ñ?q=%2B%#ignored'):
        sequence([path, 'empty'], [0, 1], recorded=['A%20b/%C3%B1?q=%2B%25', 'empty'] if ' ' in path else None)
    sequence(['empty', 'stale'], [0, 0, 2], recorded=['empty', 'stale', 'stale'])
    sequence(['empty', 'retire'], [0, 0, 2], failures=1, recorded=['empty', 'retire', 'retire'])
    sequence(['empty', 'partial'], [0, 0], failures=1)
    sequence(['empty', 'conflict', 'empty'], [0, 0, 2], failures=1)
    here = '127.0.0.1:%d' % server.server_port
    sequence(['empty'] * 3, [0, 1, 2], origins=[here, 'localhost:%d' % server.server_port, here])
    with ThreadingHTTPServer(('127.0.0.1', 0), Handler) as other:
        threading.Thread(target=other.serve_forever, daemon=True).start()
        sequence(['empty'] * 3, [0, 1, 2], origins=[here, '127.0.0.1:%d' % other.server_port, here])
        other.shutdown()
    server.shutdown()
    print('micro: 25 loopback checks and 11 connection sequences passed')
