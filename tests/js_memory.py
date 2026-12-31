"""Compare identical synthetic DOM workloads on two builds. Private desktops only."""
import argparse
import csv
import ctypes
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
from statistics import median
import threading
from time import perf_counter

import win32con as c
import win32gui as gui
import win32process as proc

import bench
import flow
import reading


def pages():
    rows = ''.join(f'<p>Row {i}: The quick brown fox jumps over the lazy dog. A short line for layout.</p>'
                   for i in range(900))
    inert = '<script src="https://example.invalid/ignore.js"></script><script>  </script>'
    active = '''<button id="b">Increment</button><script>
        let count=0; const btn=document.querySelector('#b');
        btn.onclick=()=>{document.title='Click '+(++count); btn.textContent='Increment '+count};
        document.title='Ready';</script>'''
    return {'/'+name: ('<!doctype html><html><head><title>'+name+'</title></head><body>'+code+rows+
                       '</body></html>').encode() for name, code in [('Inert', inert), ('Active', active)]}


def exercise(hwnd, handle, args, base, report):
    edit = flow.wait(lambda: flow.toolbar_edit(hwnd), 'address')
    log = args.out / 'internal.csv'

    def record(label, title, js):
        flow.wait(lambda: gui.GetWindowText(hwnd) == title+' - Brisa', title)
        start = flow.wait(lambda: reading.latest(log), 'first record')['ms']
        flow.wait(lambda: (reading.latest(log) or {}).get('ms', 0) >= start + 300, 'stable records')
        modules = {Path(proc.GetModuleFileNameEx(handle, m)).name.lower() for m in proc.EnumProcessModules(handle)}
        assert ('brisa-js.dll' in modules) == js and not {'webview2loader.dll', 'brisa-web.dll'} & modules
        row = reading.latest(log)
        report['states'][label] = dict(js=js, **row)
        return bench.capture(hwnd)[0]

    home = flow.wait(lambda: gui.GetWindowText(hwnd).split(' - ')[0] if gui.GetWindowText(hwnd) in
                     ('Home - Brisa', 'Inicio - Brisa') else '', 'home title')
    record('start', home, False)
    gui.SendMessage(edit, c.WM_SETTEXT, 0, base+args.case)
    start = perf_counter()
    gui.SendMessage(edit, c.WM_KEYDOWN, c.VK_RETURN, 1)
    active = args.case == '/Active'
    ready = 'Ready' if active else 'Inert'
    flow.wait(lambda: gui.GetWindowText(hwnd) == ready+' - Brisa', ready)
    report['ready_ms'] = round((perf_counter()-start)*1000, 2)
    image = record('initial', ready, active)
    if active:
        for i in range(3):
            x, y = flow.first_blue(image, 50)
            gui.SendMessage(hwnd, c.WM_LBUTTONDOWN, c.MK_LBUTTON, x | y << 16)
            gui.SendMessage(hwnd, c.WM_LBUTTONUP, 0, x | y << 16)
            image = record('click'+str(i+1), 'Click '+str(i+1), True)
    image.save(args.out/'page.png')
    gui.SendMessage(hwnd, c.WM_COMMAND, flow.HOME, 0)
    record('returned', home, False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('dist/brisa.exe'))
    parser.add_argument('--reference', type=Path, required=True)
    parser.add_argument('--runs', type=int, default=3)
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    args.cycles = 1
    os.environ['BRISA_PRIVATE'] = '1'
    root = args.out.resolve()
    root.mkdir(parents=True, exist_ok=False)
    ctypes.windll.user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    bodies = pages()

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path not in bodies:
                self.send_error(404)
                return
            data = bodies[self.path]
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=UTF-8')
            self.send_header('Content-Length', str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *a):
            pass

    builds = [('reference', args.reference.resolve()), ('current', args.exe.resolve())]
    result = dict(ok=True, trials=[], medians={})
    with ThreadingHTTPServer(('127.0.0.1', 0), Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        base = f'http://127.0.0.1:{server.server_port}'
        for args.case, data in bodies.items():
            for i in range(args.runs):
                for label, args.exe in builds[::1 if i%2==0 else -1]:
                    key = args.case[1:]+'-'+label
                    args.out = root/(key+'-'+str(i))
                    args.out.mkdir()
                    report = dict(key=key, errors=[], states={}, html_sha256=sha256(data).hexdigest(),
                                  files={p.name:sha256(p.read_bytes()).hexdigest() for p in
                                         (args.exe, args.exe.with_name('brisa-js.dll'))})
                    result['trials'].append(report)
                    try:
                        with (args.out/'external.csv').open('w', newline='') as f:
                            writer = csv.writer(f)
                            writer.writerow(bench.EXTERNAL)
                            flow.run(args, base, report, writer, exercise)
                    except Exception as exc:
                        report['errors'].append(repr(exc))
                    if report['errors']:
                        result['ok'] = False
                        print(key, report['errors'])
        server.shutdown()
    if result['ok']:
        for key in sorted({r['key'] for r in result['trials']}):
            trials = [r for r in result['trials'] if r['key']==key]
            result['medians'][key] = {state:{k:median(r['states'][state][k] for r in trials)
                for k in ('ws_bytes','private_ws_bytes','commit_bytes','peak_ws_bytes')}
                for state in trials[0]['states']}
    (root/'summary.json').write_text(json.dumps(result, indent=2), encoding='utf-8')
    print(json.dumps(result['medians']))
    return int(not result['ok'])


if __name__ == '__main__':
    raise SystemExit(main())
