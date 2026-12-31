"""Check static ES module resolution, limits and inert content on a private desktop."""
import argparse
from collections import Counter
import ctypes
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
from threading import Thread

import win32con as c
import win32gui as gui

import bench
import controls
import flow
from search_bar import page_color_bounds


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    args.out.mkdir(exist_ok=False, parents=True)
    os.environ['BRISA_PRIVATE'] = '1'
    controls.user.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    js, html = 'text/javascript; charset=UTF-8', 'text/html; charset=UTF-8'
    data = {
        '/': (html, b'''<html><head><title>Initial</title><base href="/base/">
            <script type=module src="entry.js"></script>
            <script type=module src="./sub/../entry.js"></script>
            <script type=module>import {label} from '../shared.js';
              if (globalThis.runs===1 && globalThis.result===label) document.title=label+' shared';
            </script></head><body><news-box><template shadowrootmode=open>
            <style>.hidden{display:none}</style><b>Rendered component</b><slot name=title></slot>
            <i class=hidden>Hidden text</i><img src=/ignore alt='Caption'>
            <script type=module>import '/never.js'</script></template>
            <span slot=title id=heading>Initial</span>Unassigned text</news-box></body></html>'''),
        '/base/entry.js': ('redirect', '/tree/start.js'),
        '/tree/start.js': (js, b'''import {label} from './sub/parts.js';
            if (import.meta.url===location.origin+'/tree/start.js') globalThis.result=label;
            document.getElementById('heading').textContent=label+' heading';'''),
        '/tree/sub/parts.js': (js, b"export {label} from '../../shared.js'"),
        '/shared.js': (js, b"globalThis.runs=(globalThis.runs||0)+1;export const label=await Promise.resolve('Module')"),
        '/unsupported': (html, b'''<title>Start</title><p>Fallback</p>
            <script>globalThis.ok=true</script>
            <script type=module src="denied.js"></script>
            <script type=module src="./denied.js"></script>
            <script type=module>import './plain.js';globalThis.ok=false</script>
            <script type=module>import './plain.js';globalThis.ok=false</script>
            <script type=module>import './denied.js';globalThis.ok=false</script>
            <script type=module>import 'bare';import 'other';globalThis.ok=false</script>
            <script type=module>import('/absent.js').catch(()=>{if(globalThis.ok)document.title='Fallback ready'})</script>'''),
        '/plain.js': ('text/plain', b'globalThis.ok=false'),
        '/denied.js': (js, b'globalThis.ok=false'),
        '/limited': (html, b'''<title>Start</title><p>Limit</p><script type=module>
            import './1.js';import './2.js';import './3.js';import './4.js';import './5.js';import './6.js';import './7.js';
            globalThis.unexpected=true</script>
            <script type=module>if(!globalThis.unexpected)document.title='Limit respected'</script>'''),
        **{f'/{i}.js': (js, b'globalThis.unexpected=true') for i in range(1,7)},
        '/origin': (html, b'''<title>Start</title><p>Local</p>
            <script type=module>import 'http://localhost:PORT/other.js';globalThis.foreign=true</script>
            <script type=module>import {value} from './right.js';if(!globalThis.foreign)document.title=value</script>'''),
        '/right.js': (js, b"export const value='Same origin'"),
        '/cycle': (html, b'''<title>Start</title><p>Cycle</p><script type=module src="a.js"></script>'''),
        '/a.js': (js, b"import {b} from './b.js';export function a(){return 'Cycle'};document.title=b()"),
        '/b.js': (js, b"import {a} from './a.js';export function b(){return a()+' ready'}"),
        '/bytes': (html, b'''<title>Start</title><p>Bytes</p><script type=module src="large.js"></script>
            <script type=module>if(!globalThis.excess)document.title='Byte limit'</script>'''),
        '/large.js': (js, b"import './excess.js';globalThis.excess=true;".ljust(704*1024)),
        '/excess.js': (js, b'globalThis.excess=true;'.ljust(72*1024)),
    }
    exe = args.exe.resolve()
    report = dict(exe_sha256=sha256(exe.read_bytes()).hexdigest(),
                  js_sha256=sha256(exe.with_name('brisa-js.dll').read_bytes()).hexdigest(),
                  hits=Counter(), errors=[], titles=[], highlights={})

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            report['hits'][self.path] += 1
            kind, body = data.get(self.path, ('text/plain', b'Unexpected'))
            if kind == 'redirect':
                self.send_response(302)
                self.send_header('Location', body)
                body = b''
            else:
                self.send_response(403 if self.path == '/denied.js' else 200)
                self.send_header('Content-Type', kind)
                body = body.replace(b':PORT/', f':{self.server.server_port}/'.encode())
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            try:
                self.wfile.write(body)
            except ConnectionError:
                if self.path != '/excess.js':
                    raise

        def log_message(self, *args):
            pass

    def exercise(hwnd, pid, folder, url, result):
        edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address')
        dpi = controls.user.GetDpiForWindow(ctypes.c_void_p(hwnd))

        def ready(title):
            flow.wait(lambda: gui.GetWindowText(hwnd) == title+' - Brisa', title)
            report['titles'].append(title)

        try:
            ready('Module shared')
            for query, visible in [('Rendered component', True), ('Module heading', True),
                                   ('Hidden text', False), ('Unassigned text', False)]:
                gui.SendMessage(hwnd, c.WM_KEYDOWN, c.VK_F3, 1)
                gui.SendMessage(edit, c.WM_SETTEXT, 0, query)
                gui.SendMessage(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
                image = bench.capture(hwnd, client_repaint=True)[0]
                image.save(args.out/(query.replace(' ', '-')+'.png'))
                box = page_color_bounds(image, dpi, (255, 227, 124))
                report['highlights'][query] = box
                controls.check(bool(box) == visible, query)
                gui.SendMessage(edit, c.WM_SETTEXT, 0, '')
                gui.SendMessage(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
                gui.SendMessage(edit, c.WM_KEYDOWN, c.VK_ESCAPE, 1)
            for path, title in [('unsupported', 'Fallback ready'), ('limited', 'Limit respected'),
                                ('origin', 'Same origin'), ('cycle', 'Cycle ready'), ('bytes', 'Byte limit')]:
                gui.SendMessage(edit, c.WM_SETTEXT, 0, url+path)
                gui.SendMessage(hwnd, c.WM_COMMAND, flow.GO, 0)
                ready(title)
            controls.check(report['hits'] == Counter(data.keys()), 'unexpected requests')
        except Exception:
            report['last_title'] = gui.GetWindowText(hwnd)
            bench.capture(hwnd, client_repaint=True)[0].save(args.out/'failure.png')
            raise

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
    summary = json.dumps(report, indent=2)+'\n'
    (args.out/'summary.json').write_text(summary, encoding='utf-8')
    print(summary)
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
