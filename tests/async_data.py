"""Exercise the native loader and QuickJS queue on a private desktop and loopback."""
import argparse
from collections import Counter
import ctypes as ct
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from io import BytesIO
import json
import os
from pathlib import Path
from threading import Event, Thread

import win32con as c
import win32gui as gui
from PIL import Image

import bench
import controls
import flow


PAGES = {
    '/': '''<title>Opening</title><p>Queued requests</p><script>
        const pending = fetch('/slow#ignored');
        const redirected = fetch('/redirect');
        const missing = new Promise((resolve,reject)=>{
            const xhr = new XMLHttpRequest(); xhr.open('GET','/missing'); xhr.responseType='json';
            xhr.onload=()=>resolve(xhr.readyState===4 && xhr.status===404 && xhr.response.error==='gone');
            xhr.onerror=reject; xhr.send();
        });
        setTimeout(()=>{document.title='Repainted';document.querySelector('p').textContent='Still waiting'},35);
        Promise.all([pending,redirected,missing]).then(async ([r,j,x])=>{
            if (document.title!=='Repainted' || await r.text()!=='first' || !j.redirected ||
                j.url!==location.origin+'/list?q=1' || (await j.json()).text!=='café' || !x) throw 1;
            document.body.textContent='Received all three responses';document.title='Queue ready';
        }).catch(()=>document.title='Queue failed');
    </script>''',
    '/bounds': '''<title>Checking</title><p>Request limits</p><script>
        const denied=p=>p.then(()=>false,()=>true);
        Promise.all([denied(fetch('/away')),denied(fetch('/large')),
            fetch('/exact').then(r=>r.text()).then(s=>s.length===262144 && s.endsWith('Z')),
            denied(fetch('/unused',{credentials:'include'})),denied(fetch('/unused',{method:'POST'})),
            denied(fetch('http://localhost:PORT/unused'))]).then(a=>{
                document.title=a.every(Boolean)?'Bounds ready':'Bounds failed '+a;
        }).catch(()=>document.title='Data failed');
    </script>''',
    '/forms': '''<title>Saving</title><p>Explicit fields</p><script>
        const data=new FormData();data.append('q','café & 1');data.append('q','a=b');
        const post={method:'POST',body:data}, denied=p=>p.then(()=>false,()=>true);
        const req=new Request('/encoded',post).clone();data.append('extra','late');
        const body=new URLSearchParams({v:'X'.repeat(16382)});
        Promise.all([fetch(req).then(r=>r.text()).then(t=>t==='accepted'),
            fetch('/see-other',{method:'POST',body}).then(r=>r.redirected && r.url.endsWith('/receipt')),
            denied(fetch('/no-replay',post)),denied(fetch('/no-replay-308',post)),
            denied(fetch('/post-away',post)),denied(fetch('http://localhost:PORT/unused',post)),
            denied(fetch('/unused',{...post,credentials:'include'})),denied(fetch('/unused',{body:data})),
            denied(fetch('/unused',{method:'POST',body:'text'})),
            denied(fetch('/unused',{method:'POST',body:new URLSearchParams({v:'X'.repeat(16383)})}))
        ]).then(a=>document.title=a.every(Boolean)?'Forms ready':'Forms failed '+a)
          .catch(()=>document.title='POST failed');</script>''',
    '/quota': '''<title>Counting</title><p>Request quota</p><script>
        Promise.allSettled(Array.from({length:17},(_,i)=>fetch('/item/'+i).then(r=>r.text()))).then(a=>{
            document.title=a[16].status==='rejected' && a.slice(0,16).every((v,i)=>v.value===String(i))
                ? 'Quota ready':'Quota failed';
        });</script>''',
    '/leaving': '''<title>Leaving</title><p>Cancel this document</p><script>
        fetch('/stale').then(r=>r.text()).then(s=>document.title=s);
        fetch('/must-not-dispatch');</script>''',
    '/next': '''<title>Next page</title><p>Fresh document</p><script>
        fetch('/fresh').then(r=>r.text()).then(s=>document.title=s);
        </script>''',
    '/stream': '''<head><title>Stream ready</title><link rel="stylesheet" href="/head.css">
        <script src="/unused.js"></script></head><body>
        <!--$?--><template id="B:0"></template>Waiting<!--/$-->
        <div hidden id="S:0"><a class="omit" href="/wrong">Hidden by head CSS</a>
        <form action="/wrong"><a href="/wrong">Hidden form</a><input name="q"></form>
        <a href="article">Completed article</a><style>a { display:none }</style>
        <script>document.title='Wrong frame';fetch('/unused')</script>
        <link rel="stylesheet" href="/unused.css"><base href="/elsewhere/">
        <iframe sandbox="allow-same-origin" src="/unused-frame"></iframe></div>
        <script>$RC("B:0","S:0")</script></body>''',
    '/article': '<title>Article opened</title><p>Followed from the original stream</p>',
    '/ordinary': '''<title>Starting</title><p>Ordinary application</p>
        <script>const example='<!--$?--><template id="B:0"></template><!--/$--><div hidden id="S:0">';
        const call='$RC("B:0","S:0")';document.title='Ordinary ready';</script>''',
    '/pictures': '''<title>Responsive images</title>
        <picture><source type="image/webp" srcset="/good.webp"><img width=84 height=50 src="/unused.png"></picture>
        <picture><source type="image/webp" srcset="/bad.webp"><img width=84 height=50 src="/fallback.png"></picture>
        <picture><source type="image/webp" srcset="/same.webp"><img width=84 height=50 src="/same.webp"></picture>''',
    '/verification': '''<title>Local verification fixture</title>
        <p>Visible instructions</p><form><label><input type=checkbox name=test>Visible control</label></form>
        <script>fetch('/must-not-dispatch').then(()=>document.title='Unexpected request',
            ()=>document.title='Restricted page')</script>''',
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    args.out.mkdir(exist_ok=False, parents=True)
    exe = args.exe.resolve()
    os.environ['BRISA_PRIVATE'] = '1'
    controls.user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
    report = dict(exe_sha256=sha256(exe.read_bytes()).hexdigest(),
                  js_sha256=sha256(exe.with_name('brisa-js.dll').read_bytes()).hexdigest(),
                  image_sha256=sha256(exe.with_name('brisa-image.dll').read_bytes()).hexdigest(),
                  net_sha256=sha256(exe.with_name('brisa-net.dll').read_bytes()).hexdigest(),
                  hits=Counter(), documents=[], credentials=[], errors=[], titles=[])
    gates = {p: (Event(), Event()) for p in ['/slow', '/stale', '/fresh']}
    colors = [(23, 149, 64), (199, 51, 35)]
    pictures = {'/bad.webp': ('image/webp', b'RIFF\0\0\0\0WEBPbroken')}
    pictures['/same.webp'] = pictures['/bad.webp']
    for path, fmt, color in [('/good.webp','WEBP',colors[0]), ('/fallback.png','PNG',colors[1])]:
        data = BytesIO()
        Image.new('RGB',(84,50),color).save(data, fmt, lossless=True)
        pictures[path] = ('image/'+fmt.lower(),data.getvalue())

    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            path = self.path
            report['hits']['POST '+path] += 1
            if self.headers.get('Cookie') or self.headers.get('Authorization'):
                report['credentials'].append(path)
            raw = self.rfile.read(int(self.headers.get('Content-Length', 0)))
            expected = {'/encoded': b'q=caf%C3%A9+%26+1&q=a%3Db', '/see-other': b'v='+b'X'*16382}
            if (raw != expected.get(path, expected['/encoded']+b'&extra=late') or
                    self.headers.get_content_type() != 'application/x-www-form-urlencoded'):
                report['errors'].append('invalid form: '+path)
            code, to = {'/see-other': (303, '/receipt'), '/no-replay': (307, '/unused'),
                        '/no-replay-308': (308, '/unused'),
                        '/post-away': (302, f'http://localhost:{self.server.server_port}/unused')}.get(path, (200, None))
            self.send_response(code)
            if to:
                self.send_header('Location', to)
            self.send_header('Set-Cookie', 'document=discard; Path=/')
            self.send_header('Content-Type', 'text/plain')
            self.send_header('Content-Length', '8' if not to else '0')
            self.end_headers()
            if not to:
                self.wfile.write(b'accepted')

        def do_GET(self):
            path = self.path
            report['hits'][path] += 1
            status, kind, body, redirect = 200, 'text/plain', b'', None
            cookie = self.headers.get('Cookie', '')
            if path in PAGES:
                report['documents'].append((path, cookie == 'document=present'))
                kind = 'text/html; charset=utf-8'
                body = PAGES[path].replace(':PORT/', f':{self.server.server_port}/').encode()
            elif path == '/head.css':
                kind, body = 'text/css', b'.omit { display:none }'
            elif path in pictures:
                kind, body = pictures[path]
            elif cookie or self.headers.get('Authorization'):
                report['credentials'].append(path)
            if path in gates:
                started, release = gates[path]
                started.set()
                if not release.wait(12):
                    report['errors'].append('Gate timed out: '+path)
                body = {'/slow': b'first', '/stale': b'Wrong document', '/fresh': b'Fresh result'}[path]
            elif path in ('/redirect', '/away', '/hop'):
                status = 302
                redirect = {'/redirect': '/list?q=1', '/away': '/hop',
                            '/hop': f'http://localhost:{self.server.server_port}/outside'}[path]
            elif path == '/list?q=1':
                kind, body = 'application/json', '{"text":"café"}'.encode()
            elif path == '/missing':
                status, kind, body = 404, 'application/json', b'{"error":"gone"}'
            elif path in ('/large', '/exact'):
                body = b'x' * (262144 - int(path == '/exact')) + b'Z'
            elif path.startswith('/item/'):
                body = path.rsplit('/', 1)[-1].encode()
            self.send_response(status)
            if path == '/verification':
                self.send_header('cf-mitigated', 'challenge')
            if redirect:
                self.send_header('Location', redirect)
            if path in ('/', '/slow'):
                self.send_header('Set-Cookie', ('document=present' if path == '/' else 'data=discard')+'; Path=/')
            self.send_header('Content-Type', kind)
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            try:
                self.wfile.write(body)
            except ConnectionError:
                if path not in ('/large', '/stale'):
                    raise

        def log_message(self, *args):
            pass

    def exercise(hwnd, pid, folder, url, result):
        edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address')

        def title(expected):
            flow.wait(lambda: gui.GetWindowText(hwnd) == expected+' - Brisa', expected)
            report['titles'].append(expected)

        def navigate(path):
            gui.SendMessage(edit, c.WM_SETTEXT, 0, url+path)
            gui.SendMessage(hwnd, c.WM_COMMAND, flow.GO, 0)

        try:
            controls.check(gates['/slow'][0].wait(6), 'no initial request')
            title('Repainted')
            controls.check(not report['hits']['/redirect'], 'queue reordered')
            gates['/slow'][1].set()
            title('Queue ready')
            bench.capture(hwnd, client_repaint=True)[0].save(args.out/'queue.png')
            navigate('bounds'); title('Bounds ready')
            navigate('forms'); title('Forms ready')
            navigate('quota'); title('Quota ready')
            navigate('leaving'); title('Leaving')
            controls.check(gates['/stale'][0].wait(6), 'no pending response')
            navigate('next')
            gates['/stale'][1].set()
            controls.check(gates['/fresh'][0].wait(6), 'new request missing')
            title('Next page')
            gates['/fresh'][1].set()
            title('Fresh result')
            navigate('stream'); title('Stream ready')
            image=bench.capture(hwnd,client_repaint=True)[0]
            image.save(args.out/'stream.png')
            link=flow.first_blue(image,50)
            controls.check(link,'missing streamed link')
            x,y=link
            gui.SendMessage(hwnd,c.WM_LBUTTONDOWN,c.MK_LBUTTON,x | y<<16)
            gui.SendMessage(hwnd,c.WM_LBUTTONUP,0,x | y<<16)
            title('Article opened')
            navigate('ordinary'); title('Ordinary ready')
            navigate('pictures'); title('Responsive images')
            def painted():
                image = bench.capture(hwnd,client_repaint=True)[0].convert('RGB')
                counts = dict((rgb,n) for n,rgb in image.getcolors(image.width*image.height))
                return image if all(counts.get(rgb,0)>1000 for rgb in colors) else None
            flow.wait(painted, 'WebP source and PNG fallback').save(args.out/'pictures.png')
            navigate('verification'); title('Restricted page')
            controls.check(gui.SendMessage(hwnd,c.WM_APP+44,0,0)==2,'lost verification state')
            bench.capture(hwnd,client_repaint=True)[0].save(args.out/'verification.png')
            expected = Counter(PAGES.keys())
            expected.update(pictures.keys())
            expected.update(['/head.css', '/slow', '/redirect', '/list?q=1', '/missing', '/away', '/hop',
                             '/large', '/exact', '/stale', '/fresh'])
            expected.update(f'/item/{i}' for i in range(16))
            expected.update(['POST /encoded', 'POST /see-other', '/receipt', 'POST /no-replay',
                             'POST /no-replay-308', 'POST /post-away'])
            controls.check(report['hits'] == expected, 'unexpected request set')
            controls.check(not report['credentials'] and report['documents'] == [(p, p!='/') for p in PAGES],
                           'document cookie did not stay isolated')
        except Exception:
            report['last_title'] = gui.GetWindowText(hwnd)
            bench.capture(hwnd, client_repaint=True)[0].save(args.out/'failure.png')
            raise
        finally:
            for _, release in gates.values():
                release.set()

    controls.controls = exercise
    with ThreadingHTTPServer(('127.0.0.1', 0), Handler) as server:
        Thread(target=server.serve_forever, daemon=True).start()
        try:
            controls.run(exe, f'http://127.0.0.1:{server.server_port}/', report)
        except Exception as exc:
            report['errors'].append(repr(exc))
        finally:
            server.shutdown()
    report['ok'] = not report['errors']
    (args.out/'summary.json').write_text(json.dumps(report, indent=2)+'\n', encoding='utf-8')
    print(report['titles'], report['errors'], report.get('last_title', ''))
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
