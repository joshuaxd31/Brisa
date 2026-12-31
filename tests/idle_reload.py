"""Windows DLL lifetime regression: python -B tests/idle_reload.py --exe dist/brisa.exe --out <empty-dir>"""
import argparse
from collections import Counter
import csv
import ctypes
import hashlib
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
from pathlib import Path
import threading
from time import monotonic

import win32con as c
import win32gui as gui
import win32process as proc

import bench
import flow


IDLE_MS = 15000
PAGES = {
    '/inicio': b'''<!doctype html><html><head><title>Inicio</title></head>
        <body><p><a href="/reloj">Abrir el reloj</a></p></body></html>''',
    '/reloj': b'''<!doctype html><html><head><title>Esperando</title></head><body>
        <p id="estado" style="background-color:#24bc79">Temporizador activo</p>
        <script>setTimeout(() => {
            const p = document.getElementById('estado');
            p.textContent = 'Temporizador terminado';
            p.style.backgroundColor = '#f56222';
            document.title = 'Terminado';
        }, 1500);</script></body></html>''',
}


def run(args, report):
    start = monotonic()
    gates = {path: threading.Event() for path in PAGES}

    def ms():
        return round((monotonic() - start) * 1000, 3)

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            report['hits'][self.path] += 1
            if self.path not in PAGES:
                self.send_error(404)
                return
            # Hold each GET until the browser's module list has been sampled.
            if not gates[self.path].wait(8):
                report['errors'].append('no module snapshot during GET ' + self.path)
                self.send_error(504)
                return
            body = PAGES[self.path]
            if self.path == '/reloj':
                report['cookie_after_unload'] = self.headers.get('Cookie') == 'language=en'
                if not report['cookie_after_unload']:
                    return self.send_error(400)
            self.send_response(200)
            if self.path == '/inicio':
                self.send_header('Set-Cookie', 'language=en; Path=/; HttpOnly')
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Cache-Control', 'no-store')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            report['response_ms'][self.path] = ms()
            self.wfile.write(body)

        def log_message(self, *args):
            pass

    def scenario(hwnd, handle, args, base, report):
        report['pid'] = proc.GetProcessId(handle)
        meter = args.out / 'internal.csv'

        def modules():
            # FreeLibrary can invalidate a handle between enumeration and lookup.
            for attempt in range(3):
                try:
                    names = {Path(proc.GetModuleFileNameEx(handle, m)).name.lower()
                             for m in proc.EnumProcessModules(handle)}
                    if args.exe.name.lower() not in names:
                        raise RuntimeError('incomplete module snapshot')
                    return 'brisa-net.dll' in names, 'brisa-js.dll' in names
                except proc.error:
                    if attempt == 2:
                        raise

        def check(label, net, js, color=None):
            actual = modules()
            step = dict(label=label, ms=ms(), net=actual[0], js=actual[1],
                        title=gui.GetWindowText(hwnd), phase=bench.latest_phase(meter))
            report['steps'].append(step)
            if actual != (net, js):
                raise AssertionError(f'{label}: expected net={net}, js={js}; saw {actual}')
            if color:
                image, _ = bench.capture(hwnd)
                image.save(args.out / (label + '.png'))
                step['color_pixels'] = sum(n for n, rgb in image.getcolors(65536) or [] if rgb == color)
                if step['color_pixels'] < 1000:
                    raise AssertionError(f'{label}: missing DOM background {color}')

        def request(path, label):
            try:
                flow.wait(lambda: report['hits'][path], 'GET ' + path)
                check(label, True, False)
            finally:
                gates[path].set()

        def ready(title):
            flow.wait(lambda: gui.GetWindowText(hwnd) == title + ' - Brisa' and
                      bench.latest_phase(meter) == 3, 'ready: ' + title)

        def unloaded():
            net, js = modules()
            elapsed = round(ms() - report['response_ms']['/inicio'], 3)
            if js:
                raise AssertionError('brisa-js.dll on static page')
            if net:
                report['last_net_loaded_ms'] = elapsed
                return False
            report['first_net_absent_ms'] = elapsed
            # GetTickCount64 has coarser resolution than the test clock.
            if elapsed < IDLE_MS - 50:
                raise AssertionError(f'early brisa-net.dll unload at {elapsed} ms')
            return True

        try:
            edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address EDIT')
            check('home', False, False)
            gui.SendMessage(edit, c.WM_SETTEXT, 0, base + '/inicio')
            gui.PostMessage(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
            request('/inicio', 'initial_get')
            ready('Inicio')
            check('static', True, False)
            flow.wait(unloaded, 'brisa-net.dll still loaded after idle', IDLE_MS / 1000 + 3)
            ready('Inicio')
            image, _ = bench.capture(hwnd)
            image.save(args.out / 'idle.png')
            top = gui.ScreenToClient(hwnd, gui.GetWindowRect(edit)[2:])[1] + 4
            point = flow.first_blue(image, top)
            if not point:
                raise AssertionError('missing link on idle page')
            check('idle', False, False)
            x, y = point
            gui.PostMessage(hwnd, c.WM_LBUTTONDOWN, c.MK_LBUTTON, (y << 16) | x)
            gui.PostMessage(hwnd, c.WM_LBUTTONUP, 0, (y << 16) | x)
            request('/reloj', 'link_get')
            ready('Esperando')
            check('timer', True, True, (36, 188, 121))
            ready('Terminado')
            flow.wait(lambda: not modules()[1], 'brisa-js.dll still loaded after timer', 2)
            check('finished', True, False, (245, 98, 34))
        finally:
            for gate in gates.values():
                gate.set()

    with HTTPServer(('127.0.0.1', 0), Handler) as server:
        report['base'] = f'http://127.0.0.1:{server.server_port}'
        worker = threading.Thread(target=server.serve_forever, args=(.05,), daemon=True)
        worker.start()
        try:
            with (args.out / 'external.csv').open('w', newline='', encoding='ascii') as f:
                writer = csv.writer(f)
                writer.writerow(bench.EXTERNAL)
                flow.run(args, report['base'], report, writer, scenario)
        finally:
            server.shutdown()
            worker.join()
    if report['hits'] != Counter({path: 1 for path in PAGES}):
        raise AssertionError(f"unexpected requests: {report['hits']}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    args.cycles = 0  # flow.run's single-session deadline
    args.exe = args.exe.resolve()
    args.out = args.out.resolve()
    args.out.mkdir(parents=True, exist_ok=True)
    if any(args.out.iterdir()):
        parser.error('use an empty output directory')
    ctypes.windll.user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    report = dict(exe=str(args.exe), exe_sha256=hashlib.sha256(args.exe.read_bytes()).hexdigest(),
                  hits=Counter(), response_ms={}, steps=[], errors=[])
    try:
        run(args, report)
        with (args.out / 'internal.csv').open(encoding='utf-8-sig', newline='') as f:
            if any(row['phase'] == '4' for row in csv.DictReader(f)):
                report['errors'].append('browser reported an error page')
    except Exception as exc:
        report['errors'].append(f'{type(exc).__name__}: {exc}')
    report['ok'] = not report['errors']
    summary = json.dumps(report, indent=2)
    (args.out / 'summary.json').write_text(summary + '\n', encoding='utf-8')
    print(summary)
    return 0 if report['ok'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
