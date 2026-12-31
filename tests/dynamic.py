"""Serve a new nonce over HTTP, then exercise Brisa's live DOM, CSS and scrolling."""
from collections import Counter
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import argparse
import ctypes
import json
import os
import secrets
import threading
import time

from PIL import ImageChops
import win32con as c
import win32gui as gui

import bench
import controls
import flow


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    os.environ['BRISA_PRIVATE'] = '1'
    out = args.out
    out.mkdir(exist_ok=True, parents=True)
    nonce = secrets.token_hex(4)
    report = dict(nonce=nonce, hits=Counter(), errors=[])
    css = b'@media screen and (min-width:20em) {#estado {background-color:#24bc79; font-size:24px} .oculto {display:none}}'
    js = f'''const nonce = '{nonce}';
        document.addEventListener('DOMContentLoaded', () => {{
          const target = document.querySelector('#estado');
          target.textContent = 'JavaScript y CSS externos: ' + nonce;
          document.getElementById('boton').addEventListener('click', () => {{
            target.innerHTML='<strong>Clic: '+ nonce +'</strong>';
            target.style.backgroundColor='#f56222';
            document.title='Clic ' + nonce;
          }});
          if (globalThis.order==='classic/deferred/module/inline' && globalThis.runs===1 &&
              document.URL===location.origin+'/' && document.location===location)
            setTimeout(() => document.title='Listo ' + nonce, 200);
        }});'''.encode()
    body = '''<!doctype html><html><head><title>Inicial</title>
        <template><base href="/ignored/"></template><base href=" /assets/ "><base href="/wrong/">
        <link rel="stylesheet" disabled href="/ignore.css">
        <link rel="alternate stylesheet" href="/ignore.css">
        <link rel="stylesheet" media="(max-width:10px)" href="/ignore.css">
        <link rel="preload stylesheet" media="only screen and (min-width:320px)" href="estilo.css?a=x&amp;b=y">
        <template><script src="/ignore.js"></script></template>
        <script type="application/json" src="/ignore.js"></script>
        <script nomodule src="/ignore.js"></script>
        <script src="/late.js" defer></script>
        <script type="module" src="/module.js"></script>
        <script type="module">import {word} from './lib.js'; if(word==='module')globalThis.order+='/inline'</script>
        <script type="text/javascript ; charset=utf-8" src="dinamico.js"></script>
        <script>globalThis.order='classic'</script></head><body>
        <button id="boton">Cambiar color</button>
        <p id="estado">Esperando</p><p class="oculto" style="background:#ff00ff">ERROR</p>
        <!-- <script src="/ignore.js"></script> -->
        <script>const example='<link rel="stylesheet" href="/ignored.css">';</script>'''
    body += ''.join(f'<p>Párrafo {i}. Prueba de desplazamiento y pintura parcial en la ventana.</p>' for i in range(100))
    routes = {'/': ('text/html; charset=utf-8', (body+'</body></html>').encode()),
              '/assets/estilo.css?a=x&b=y': ('text/css', css), '/assets/dinamico.js': ('text/javascript', js),
              '/late.js': ('application/javascript', b"globalThis.order+='/deferred'"),
              '/module.js': ('text/javascript', b"import {word} from './assets/lib.js';"
                             b"export const x=await Promise.resolve('/'+word);"
                             b"if(import.meta.url===location.origin+'/module.js')globalThis.order+=x"),
              '/assets/lib.js': ('text/javascript', b"globalThis.runs=(globalThis.runs||0)+1;export const word='module'")}

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            report['hits'][self.path] += 1
            kind, data = routes.get(self.path, ('text/plain', b'Unexpected'))
            self.send_response(200 if self.path in routes else 404)
            self.send_header('Content-Type', kind)
            self.send_header('Content-Length', str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *args):
            pass

    def exercise(hwnd, *_):
        def capture(name=None):
            im, _ = bench.capture(hwnd, client_repaint=True)
            if name:
                im.save(out / (name + '.png'))
            return im

        def ready(label):
            target = f'{label} {nonce} - Brisa'
            flow.wait(lambda: gui.GetWindowText(hwnd) == target, target)
            report[label] = gui.GetWindowText(hwnd)

        try:
            ready('Listo')
            start = capture('listo')
            colors = {rgb: n for n, rgb in start.getcolors(65536)}
            assert colors.get((36, 188, 121), 0) > 1500 and (255, 0, 255) not in colors, 'CSS colors'
            x, y = flow.first_blue(start, 48)
            gui.SendMessage(hwnd, c.WM_LBUTTONDOWN, c.MK_LBUTTON, (y << 16) | x)
            gui.SendMessage(hwnd, c.WM_LBUTTONUP, 0, (y << 16) | x)
            ready('Clic')
            clicked = capture('clic')
            assert any(rgb == (245, 98, 34) and n > 1000 for n, rgb in clicked.getcolors(65536)), 'JS style change'
            box = (0, 50, clicked.width, clicked.height - 60)
            samples = []
            for direction in [-1]*16 + [1]*16:
                gui.SendMessage(hwnd, c.WM_MOUSEWHEEL, (direction*120 & 65535) << 16, 0)
                frame = capture().crop(box)
                count = sum(n for n, rgb in frame.getcolors(65536) if max(rgb) < 135)
                assert count > 400, 'blank document after scroll'
                samples.append(count)
            report['scroll_frames'] = len(samples)
            report['min_ink_pixels'] = min(samples)
            diff = ImageChops.difference(frame, clicked.crop(box))
            report['restored_diff'] = diff.getbbox()
            assert not report['restored_diff'], 'wheel round trip changed page pixels'
            assert report['hits'] == Counter({key: 1 for key in routes}), report['hits']
        except Exception:
            capture('fallo')
            report['last_title'] = gui.GetWindowText(hwnd)
            raise

    ctypes.windll.user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    controls.controls = exercise
    with ThreadingHTTPServer(('127.0.0.1', 0), Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            controls.run(args.exe.resolve(), f'http://127.0.0.1:{server.server_port}/', report)
        except Exception as exc:
            report['errors'].append(f'{type(exc).__name__}: {exc}')
        finally:
            server.shutdown()
    report['ok'] = not report['errors']
    summary = json.dumps(report, indent=2)
    (out/'summary.json').write_text(summary, encoding='utf-8')
    print(summary)
    return int(not report['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
